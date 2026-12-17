#include "epss-ppm.h"

enum {
    Op8tSize = 1212, Op8tCpuRows = 204, Op8tDomainBytes = 336,
    Op8tFrequencyOffset = 16, In2010XoKHz = 19200
};
static const IN2010_EPSS_TOPOLOGY topology[] = {{0,4,0x0f},{1,3,0x70},{2,1,0x80}};

static ULONG u32le(const UCHAR *p) {
    return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
}

NTSTATUS In2010GetEpssTopology(ULONG cpu, IN2010_EPSS_TOPOLOGY *out) {
    if (!out || cpu >= 8) return STATUS_INVALID_PARAMETER;
    *out = topology[cpu < 4 ? 0 : (cpu < 7 ? 1 : 2)];
    return STATUS_SUCCESS;
}

static NTSTATUS decode_domain(const UCHAR *rows, ULONG alternateKHz, IN2010_EPSS_DOMAIN *out) {
    ULONG previousFrequency = 0;
    BOOLEAN allKnown = TRUE;
    for (ULONG i = 0; i < IN2010_EPSS_MAX_ROWS; ++i) {
        ULONG bits = u32le(rows + sizeof(ULONG) * i);
        ULONG cores = (bits >> 16) & 7;
        BOOLEAN usesXo = (bits >> 30) != 0;
        ULONG khz = usesXo ? In2010XoKHz * (bits & 0xff) : alternateKHz;
        /* Each board DT frequency-domain spec has max_cores=4. Conditional/boost
         * rows outside this verified table need their own eligibility policy. */
        if (cores != 4 || (!khz && usesXo)) return STATUS_NOT_SUPPORTED;
        if (i && previousFrequency == khz) {
            out->Count = (UCHAR)i;
            out->FrequenciesKnown = allKnown;
            return STATUS_SUCCESS;
        }
        if (i && previousFrequency > khz && khz) return STATUS_DATA_ERROR;
        out->FrequencyKHz[i] = khz;
        previousFrequency = khz;
        if (!khz) allKnown = FALSE;
    }
    return STATUS_DATA_ERROR;
}

NTSTATUS In2010ReadEpssTable(const UCHAR *acpi, SIZE_T bytes, ULONG alternatePllHz,
                             IN2010_EPSS_TABLE *out) {
    static const char identity[] = "OP8MU BRDPERF1";
    if (!out) return STATUS_INVALID_PARAMETER;
    out->Valid = FALSE;
    if (!acpi || bytes != Op8tSize) return STATUS_INVALID_PARAMETER;
    if (u32le(acpi) != 0x5438504f || u32le(acpi+4) != bytes || acpi[8] != 1 ||
        u32le(acpi+36) != 1 || u32le(acpi+40) != 0x04030201 ||
        u32le(acpi+44) != IN2010_EPSS_DOMAINS || u32le(acpi+48) != IN2010_EPSS_MAX_ROWS) return STATUS_DATA_ERROR;
    for (ULONG i=0; i<sizeof(identity)-1; ++i)
        if (acpi[10+i] != (UCHAR)identity[i]) return STATUS_DATA_ERROR;
    UCHAR sum=0;
    for (SIZE_T i=0; i<bytes; ++i) sum=(UCHAR)(sum+acpi[i]);
    if (sum) return STATUS_CRC_ERROR;
    if (alternatePllHz && alternatePllHz < 2000) return STATUS_INVALID_PARAMETER;
    for (ULONG d=0; d<IN2010_EPSS_DOMAINS; ++d) {
        const UCHAR *rows=acpi+Op8tCpuRows+d*Op8tDomainBytes+Op8tFrequencyOffset;
        NTSTATUS rc=decode_domain(rows, alternatePllHz/2000, &out->Domain[d]);
        if (!NT_SUCCESS(rc)) return rc;
    }
    out->Valid=TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS lookup(const IN2010_EPSS_TABLE *table, ULONG cpu, const IN2010_EPSS_DOMAIN **out,
                       IN2010_EPSS_TOPOLOGY *t) {
    NTSTATUS rc=In2010GetEpssTopology(cpu,t);
    if (!NT_SUCCESS(rc)) return rc;
    if (!table || !table->Valid) return STATUS_INVALID_DEVICE_STATE;
    *out=&table->Domain[t->DomainId];
    if (!(*out)->FrequenciesKnown) return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

NTSTATUS In2010QueryEpssStates(const IN2010_EPSS_TABLE *table, ULONG cpu,
                               PEP_PPM_QUERY_DISCRETE_PERF_STATES *query) {
    const IN2010_EPSS_DOMAIN *d;
    IN2010_EPSS_TOPOLOGY t;
    NTSTATUS rc=lookup(table,cpu,&d,&t);
    if (!NT_SUCCESS(rc)) return rc;
    if (!query || !query->States) return STATUS_INVALID_PARAMETER;
    /* PoFx supplies the count negotiated in DiscretePerformanceStateCount. */
    if (query->Count != d->Count) return STATUS_INFO_LENGTH_MISMATCH;
    for (ULONG os=0; os<query->Count; ++os) {
        ULONG khz=d->FrequencyKHz[d->Count-1-os];
        PEP_PROCESSOR_PERF_STATE state={0};
        state.Performance=khz;     /* platform scale used by the capabilities below */
        state.Frequency=(khz+500)/1000; /* WDK specifies whole MHz */
        query->States[os]=state;
    }
    return STATUS_SUCCESS;
}

NTSTATUS In2010QueryEpssCapabilities(const IN2010_EPSS_TABLE *table, ULONG cpu,
                                     const IN2010_EPSS_THRESHOLDS *limits,
                                     PEP_PPM_QUERY_PERF_CAPABILITIES *out) {
    const IN2010_EPSS_DOMAIN *d;
    IN2010_EPSS_TOPOLOGY t;
    NTSTATUS rc=lookup(table,cpu,&d,&t);
    if (!NT_SUCCESS(rc)) return rc;
    if (!out || !limits || !limits->NominalKHz || !limits->LowestNonlinearKHz) return STATUS_INVALID_PARAMETER;
    if (limits->LowestNonlinearKHz > limits->NominalKHz) return STATUS_DATA_ERROR;
    BOOLEAN hasNominal=FALSE, hasKnee=FALSE;
    for (ULONG i=0; i<d->Count; ++i) {
        hasNominal |= d->FrequencyKHz[i]==limits->NominalKHz;
        hasKnee |= d->FrequencyKHz[i]==limits->LowestNonlinearKHz;
    }
    if (!hasNominal || !hasKnee) return STATUS_DATA_ERROR;
    PEP_PPM_QUERY_PERF_CAPABILITIES caps={0};
    caps.HighestPerformance=d->FrequencyKHz[d->Count-1];
    caps.NominalPerformance=limits->NominalKHz;
    caps.LowestNonlinearPerformance=limits->LowestNonlinearKHz;
    caps.LowestPerformance=d->FrequencyKHz[0];
    caps.DomainId=t.DomainId;caps.DomainMembers=t.DomainMembers;
    *out=caps;
    return STATUS_SUCCESS;
}

NTSTATUS In2010ResolveEpssState(const IN2010_EPSS_TABLE *table, ULONG cpu, UCHAR ordinal,
                                ULONG *index, ULONG *requestedKHz) {
    const IN2010_EPSS_DOMAIN *d;
    IN2010_EPSS_TOPOLOGY t;
    NTSTATUS rc=lookup(table,cpu,&d,&t);
    if (!NT_SUCCESS(rc)) return rc;
    if (!index || !requestedKHz || ordinal>=d->Count) return STATUS_INVALID_PARAMETER;
    *index=(ULONG)d->Count-1-ordinal;
    *requestedKHz=d->FrequencyKHz[*index];
    return STATUS_SUCCESS;
}
