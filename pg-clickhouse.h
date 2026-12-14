/*
 * PostgreSQL bindings shared by pg-clickhouse encoders and decoders
 *
 * Define PGCH_IMPLEMENTATION in one translation unit. Include this header
 * without that definition everywhere else. Consumers provide transport,
 * block framing, and query execution
 */

#ifndef PG_CLICKHOUSE_H
#define PG_CLICKHOUSE_H

#include "postgres.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "access/tupdesc.h"
#include "datatype/timestamp.h"
#include "utils/palloc.h"

#include "clickhouse.h"

#ifdef __cplusplus
extern "C" {
#endif

/* PostgreSQL added pg_noreturn in version 18 */
#ifndef pg_noreturn
#define pg_noreturn pg_attribute_noreturn()
#endif

/* ---- errors --------------------------------------------------------- */

/*
 * Define as a string literal in build flags to prefix every reported error
 * Leave undefined for no prefix
 */
#ifndef PGCH_MSG_PREFIX
#define PGCH_MSG_PREFIX ""
#endif

#define pgch_error(sqlstate, msg)                                                      \
    ereport(ERROR, errcode(sqlstate), errmsg(PGCH_MSG_PREFIX "%s", msg))

#define pgch_errorf(sqlstate, fmt, ...)                                                \
    ereport(ERROR, errcode(sqlstate), errmsg(PGCH_MSG_PREFIX fmt, __VA_ARGS__))

/*
 * Raise ERROR with `what` before clickhouse-c error message and `where`
 * parenthesized after it, both optional
 */
pg_noreturn extern void
pgch_raise(const chc_err* err, int sqlstate, const char* what, const char* where);

/* ---- allocator ------------------------------------------------------ */

/*
 * Allocate clickhouse-c data in CurrentMemoryContext
 * Switch contexts before calling clickhouse-c to control allocation lifetime
 */
extern const chc_alloc pgch_alloc;

/*
 * Return a zeroed input parser
 * Available when implementation translation unit defines CHC_IMPLEMENTATION
 */
extern chc_in*
pgch_in_alloc(void);

/* ---- type mapping --------------------------------------------------- */

/* Map scalar ClickHouse kinds to decoded Datum OIDs */
extern const Oid pgch_kind_oids[CHC_KIND_COUNT];

/* Report ClickHouse unsigned integer kinds */
static inline bool
pgch_kind_is_unsigned(chc_kind kind) {
    return kind >= CHC_UINT8 && kind <= CHC_UINT512;
}

/* Provide powers of ten for supported DateTime64 and Time64 scales */
extern const int64_t pgch_pow10[10];

/*
 * Convert ClickHouse interval type to postgres interval description.
 * One field set to scaling factor, except nanoseconds come back zeroed.
 */
extern Interval
pgch_interval_unit_of(const chc_type* type);

/*
 * Return OID describing Datum produced by pgch_read_value
 * Return ANYARRAYOID for pgch_array and RECORDOID for pgch_tuple
 */
extern Oid
pgch_datum_oid(const chc_type* type);

/*
 * Return PostgreSQL column type for a ClickHouse type
 * Resolve Array to PostgreSQL array type for its leaf element
 */
extern Oid
pgch_native_oid(const chc_type* type);

/*
 * Return pgch_native_oid result and add `what` to unsupported-type errors
 * Pass NULL to omit context
 */
extern Oid
pgch_native_oid_for(const chc_type* type, const char* what);

/* Remove Nullable and LowCardinality wrappers, report detected nullability */
extern const chc_type*
pgch_unwrap(const chc_type* type, bool* out_nullable);

/* ---- CH type -> PG column ------------------------------------------- */

/* PostgreSQL column metadata for a ClickHouse type */
typedef struct pgch_pg_type {
    Oid typid;
    int32 typmod;
    int ndims;
    bool nullable;
    bool truncated;
} pgch_pg_type;

/* Map a parsed ClickHouse type to PostgreSQL column metadata */
extern pgch_pg_type
pgch_pg_type_for(const chc_type* type, const char* what);

/* Check whether metadata can define a table column */
extern bool
pgch_pg_type_is_column(pgch_pg_type type);

/* ---- PG type -> CH type name ---------------------------------------- */

/* Configure optional PostgreSQL to ClickHouse type mappings */
typedef struct pgch_type_opts {
    bool json_as_json;      /* Map json and jsonb to JSON instead of String */
    bool low_cardinality;   /* Wrap String columns in LowCardinality */
    bool numeric_as_string; /* Map unconstrained numeric to String */
} pgch_type_opts;

/*
 * Return palloc'd ClickHouse type declaration for a PostgreSQL column
 * Include required Nullable wrapper, pass NULL opts for defaults
 * Array elements stay Nullable regardless of notnull
 */
extern char*
pgch_ch_type_for(Oid typid, int32 typmod, bool notnull, const pgch_type_opts* opts);

/*
 * Return true when typid is the pgvector extension's vector type, matched by
 * type and extension name so pgvector need not be installed
 */
extern bool
pgch_is_pgvector_type(Oid typid);

/* Return palloc'd ClickHouse identifier, quoted when needed */
extern char*
pgch_quote_ch_ident(const char* name);

/* Return true when attribute carries a value in a Native stream */
static inline bool
pgch_attr_is_streamed(Form_pg_attribute attr) {
    return !attr->attisdropped && !attr->attgenerated;
}

/* Return palloc'd `name type, ...` declaration for streamed attributes */
extern char*
pgch_structure_from_tupdesc(TupleDesc desc, const pgch_type_opts* opts);

/* ---- server settings ------------------------------------------------ */

/*
 * Apply to ClickHouse queries that return Native data for this library
 * Only what the wire format needs; a nullable Tuple, which the geometric types
 * map to, additionally needs allow_experimental_nullable_tuple_type from the
 * query builder
 */
#define PGCH_NATIVE_SETTINGS                                                           \
    "output_format_native_encode_types_in_binary_format=0,"                            \
    "output_format_native_write_json_as_string=1"

/* Use for chDB and clickhouse-local Native framing */
extern const chc_block_opts pgch_block_opts_local;

/*
 * Return palloc'd ClickHouse session_timezone matching PostgreSQL TimeZone
 * DateTime64 without time zone, which timestamp maps to, reads and prints text
 * in this zone
 */
extern char*
pgch_session_timezone(void);

/* ---- Intermediate Array / Tuple representations --------------------- */

/*
 * Represent decoded or staged arrays
 * For ndim greater than one, each datum points to a child pgch_array
 */
typedef struct pgch_array {
    Datum* datums;
    bool* nulls;
    size_t len;
    int ndim;             /* Nesting depth, at least one */
    Oid item_type;        /* PostgreSQL leaf type */
    const chc_type* type; /* Decoded ClickHouse type, NULL for staged arrays */
} pgch_array;

/* Represent a decoded ClickHouse Tuple */
typedef struct pgch_tuple {
    Datum* datums;
    bool* nulls;
    Oid* types; /* Datum types */
    size_t len;
    const chc_type* type; /* Decoded ClickHouse Tuple, Map or Nested type */
} pgch_tuple;

/* ---- byte buffer ---------------------------------------------------- */

/* Store growable bytes in CurrentMemoryContext */
typedef struct pgch_buf {
    uint8_t* data;
    size_t len;
    size_t cap;
} pgch_buf;

extern void
pgch_buf_reserve(pgch_buf* b, size_t need);
extern void
pgch_buf_append(pgch_buf* b, const void* src, size_t n);
extern void
pgch_buf_append_zero(pgch_buf* b, size_t n);
extern void
pgch_buf_reset(pgch_buf* b);

/* Initialize a write-only chc_io that appends to b, b must outlive out_io */
extern void
pgch_buf_io(pgch_buf* b, chc_io* out_io);

#ifdef PGCH_IMPLEMENTATION

#include <string.h>

#include "access/htup_details.h"
#include "access/transam.h"
#include "catalog/dependency.h"
#include "catalog/pg_type.h"
#include "commands/extension.h"
#include "fmgr.h"
#include "lib/stringinfo.h"
#include "pgtime.h"
#include "port/pg_bswap.h"
#include "utils/date.h"
#include "utils/lsyscache.h"
#include "utils/syscache.h"

/* ClickHouse uses Unix epoch, PostgreSQL uses 2000-01-01 */
#define PGCH__DATE_OFFSET (POSTGRES_EPOCH_JDATE - UNIX_EPOCH_JDATE)

/* Convert fixed-width values between host and ClickHouse byte order */
#define PGCH__LE8(v) (v)
#ifdef WORDS_BIGENDIAN
#define PGCH__LE16(v) pg_bswap16(v)
#define PGCH__LE32(v) pg_bswap32(v)
#define PGCH__LE64(v) pg_bswap64(v)
#else
#define PGCH__LE16(v) (v)
#define PGCH__LE32(v) (v)
#define PGCH__LE64(v) (v)
#endif

/* ---- errors --------------------------------------------------------- */

static const char*
pgch__where(const char* what) {
    return what ? psprintf(" (%s)", what) : "";
}

void
pgch_raise(const chc_err* err, int sqlstate, const char* what, const char* where) {
    const char* m = (err && err->msg[0]) ? err->msg : "unknown error";

    ereport(
        ERROR,
        errcode(sqlstate),
        errmsg(PGCH_MSG_PREFIX "%s%s%s", what ? what : "", m, pgch__where(where))
    );
}

/* ---- allocator ------------------------------------------------------ */

static void*
pgch__alloc(void* ud pg_attribute_unused(), size_t n) {
    return MemoryContextAllocHuge(CurrentMemoryContext, n);
}

static void*
pgch__realloc(
    void* ud pg_attribute_unused(),
    void* p,
    size_t old_bytes pg_attribute_unused(),
    size_t new_bytes
) {
    if (!p) {
        return MemoryContextAllocHuge(CurrentMemoryContext, new_bytes);
    }
    return repalloc_huge(p, new_bytes);
}

static void
pgch__free(
    void* ud pg_attribute_unused(),
    void* p,
    size_t bytes pg_attribute_unused()
) {
    if (p) {
        pfree(p);
    }
}

const chc_alloc pgch_alloc = {
    .ud      = NULL,
    .alloc   = pgch__alloc,
    .realloc = pgch__realloc,
    .free    = pgch__free,
};

#ifdef CHC_IMPLEMENTATION
chc_in*
pgch_in_alloc(void) {
    return palloc0(sizeof(chc_in));
}
#endif

/* ---- casts ---------------------------------------------------------- */

/*
 * PostgreSQL cast functions accept a value, optional type modifier, and
 * optional flag indicating an explicit cast
 */
static inline Datum
pgch__cast_call(FmgrInfo* fn, Datum val, int32 typmod, bool is_explicit) {
    if (fn->fn_nargs > 2) {
        return FunctionCall3(fn, val, Int32GetDatum(typmod), BoolGetDatum(is_explicit));
    }
    if (fn->fn_nargs > 1) {
        return FunctionCall2(fn, val, Int32GetDatum(typmod));
    }
    return FunctionCall1(fn, val);
}

/* ---- type mapping --------------------------------------------------- */

const Oid pgch_kind_oids[CHC_KIND_COUNT] = {
    [CHC_INT8]         = INT2OID,
    [CHC_INT16]        = INT2OID,
    [CHC_UINT8]        = INT2OID,
    [CHC_BOOL]         = BOOLOID,
    [CHC_INT32]        = INT4OID,
    [CHC_UINT16]       = INT4OID,
    [CHC_INT64]        = INT8OID,
    [CHC_UINT32]       = INT8OID,
    [CHC_FLOAT32]      = FLOAT4OID,
    [CHC_BFLOAT16]     = FLOAT4OID,
    [CHC_FLOAT64]      = FLOAT8OID,
    [CHC_UINT64]       = NUMERICOID,
    [CHC_INT128]       = NUMERICOID,
    [CHC_UINT128]      = NUMERICOID,
    [CHC_INT256]       = NUMERICOID,
    [CHC_UINT256]      = NUMERICOID,
    [CHC_INT512]       = NUMERICOID,
    [CHC_UINT512]      = NUMERICOID,
    [CHC_DECIMAL32]    = NUMERICOID,
    [CHC_DECIMAL64]    = NUMERICOID,
    [CHC_DECIMAL128]   = NUMERICOID,
    [CHC_DECIMAL256]   = NUMERICOID,
    [CHC_DECIMAL512]   = NUMERICOID,
    [CHC_STRING]       = BYTEAOID,
    [CHC_FIXED_STRING] = BYTEAOID,
    [CHC_ENUM8]        = BYTEAOID,
    [CHC_ENUM16]       = BYTEAOID,
    [CHC_JSON]         = BYTEAOID,
    [CHC_OBJECT]       = BYTEAOID,
    [CHC_DATE]         = DATEOID,
    [CHC_DATE32]       = DATEOID,
    [CHC_DATETIME]     = TIMESTAMPTZOID,
    [CHC_DATETIME64]   = TIMESTAMPTZOID,
    [CHC_TIME]         = TIMEOID,
    [CHC_TIME64]       = TIMEOID,
    [CHC_UUID]         = UUIDOID,
    [CHC_IPV4]         = INETOID,
    [CHC_IPV6]         = INETOID,
    [CHC_POINT]        = POINTOID,
    [CHC_RING]         = POLYGONOID,
    [CHC_LINE_STRING]  = PATHOID,
    [CHC_INTERVAL]     = INT8OID, /* Unit count, conversion applies the unit */
};

const int64_t pgch_pow10[10] = {
    1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000,
};

Interval
pgch_interval_unit_of(const chc_type* type) {
    static const Interval units[] = {
        [CHC_INTERVAL_NANOSECOND]  = { 0 }, /* Below microsecond */
        [CHC_INTERVAL_MICROSECOND] = { .time = 1 },
        [CHC_INTERVAL_MILLISECOND] = { .time = 1000 },
        [CHC_INTERVAL_SECOND]      = { .time = USECS_PER_SEC },
        [CHC_INTERVAL_MINUTE]      = { .time = USECS_PER_MINUTE },
        [CHC_INTERVAL_HOUR]        = { .time = USECS_PER_HOUR },
        [CHC_INTERVAL_DAY]         = { .day = 1 },
        [CHC_INTERVAL_WEEK]        = { .day = 7 },
        [CHC_INTERVAL_MONTH]       = { .month = 1 },
        [CHC_INTERVAL_QUARTER]     = { .month = 3 },
        [CHC_INTERVAL_YEAR]        = { .month = MONTHS_PER_YEAR },
    };
    chc_interval_unit unit = chc_type_interval_unit(type);

    if (unit == CHC_INTERVAL_NONE || (size_t)unit >= lengthof(units)) {
        pgch_errorf(
            ERRCODE_FDW_INVALID_DATA_TYPE,
            "unsupported Interval unit \"%s\"",
            chc_type_name(type, NULL)
        );
    }
    return units[unit];
}

static Oid
pgch__datum_oid(const chc_type* type, const char* what) {
    chc_kind kind = chc_type_kind(type);
    Oid oid       = pgch_kind_oids[kind];

    if (OidIsValid(oid)) {
        return oid;
    }

    switch (kind) {
    case CHC_VOID:
    case CHC_NOTHING:
        return InvalidOid;
    case CHC_NULLABLE:
    case CHC_LOW_CARDINALITY:
    case CHC_SIMPLE_AGGREGATE_FUNCTION:
        return pgch__datum_oid(chc_type_child(type, 0), what);
    case CHC_ARRAY:
    /* Geo types above Point, Ring and LineString nest Array layers over them */
    case CHC_POLYGON:
    case CHC_MULTI_POLYGON:
    case CHC_MULTI_LINE_STRING:
    case CHC_MULTI_POINT:
    /* Map and Nested map to PostgreSQL arrays of records */
    case CHC_MAP:
    case CHC_NESTED:
    case CHC_QBIT:
        return ANYARRAYOID;
    case CHC_TUPLE:
        return RECORDOID;
    default:
        pgch_errorf(
            ERRCODE_FDW_INVALID_DATA_TYPE,
            "unsupported column type \"%s\"%s",
            chc_type_name(type, NULL),
            pgch__where(what)
        );
    }
    pg_unreachable();
}

Oid
pgch_datum_oid(const chc_type* type) {
    return pgch__datum_oid(type, NULL);
}

Oid
pgch_native_oid_for(const chc_type* type, const char* what) {
    chc_kind kind = chc_type_kind(type);
    Oid oid       = pgch_kind_oids[kind];

    switch (kind) {
    case CHC_STRING:
    case CHC_FIXED_STRING:
    case CHC_ENUM8:
    case CHC_ENUM16:
        return TEXTOID;
    case CHC_JSON:
    case CHC_OBJECT:
        return JSONBOID;
    case CHC_INTERVAL:
        return INTERVALOID;
    default:
        break;
    }
    if (OidIsValid(oid)) {
        return oid;
    }

    switch (kind) {
    case CHC_NULLABLE:
    case CHC_LOW_CARDINALITY:
    case CHC_SIMPLE_AGGREGATE_FUNCTION:
        return pgch_native_oid_for(chc_type_child(type, 0), what);
    /* PostgreSQL has no multi-geometry types, so their rings become arrays */
    case CHC_POLYGON:
    case CHC_MULTI_POLYGON:
        return POLYGONARRAYOID;
    case CHC_MULTI_LINE_STRING:
        return PATHARRAYOID;
    case CHC_MULTI_POINT:
        return POINTARRAYOID;
    case CHC_MAP:
    case CHC_NESTED:
        return RECORDARRAYOID;
    case CHC_QBIT:
        return get_array_type(pgch_kind_oids[chc_type_kind(chc_type_child(type, 0))]);
    case CHC_ARRAY: {
        /* PostgreSQL uses one array type for every nesting depth */
        const chc_type* leaf = type;

        while (chc_type_kind(leaf) == CHC_ARRAY) {
            leaf = chc_type_child(leaf, 0);
        }
        Oid array_type = pgch_native_oid_for(leaf, what);
        /* Map and the multi-geometry types already name an array type */
        if (!type_is_array(array_type)) {
            array_type = get_array_type(array_type);
        }
        if (!OidIsValid(array_type)) {
            pgch_errorf(
                ERRCODE_FDW_INVALID_DATA_TYPE,
                "no PG array type for \"%s\"%s",
                chc_type_name(leaf, NULL),
                pgch__where(what)
            );
        }
        return array_type;
    }
    default:
        return pgch__datum_oid(type, what);
    }
}

Oid
pgch_native_oid(const chc_type* type) {
    return pgch_native_oid_for(type, NULL);
}

const chc_type*
pgch_unwrap(const chc_type* type, bool* out_nullable) {
    bool nullable = false;

    /* ClickHouse stores SimpleAggregateFunction values as its argument type */
    if (chc_type_kind(type) == CHC_SIMPLE_AGGREGATE_FUNCTION) {
        type = chc_type_child(type, 0);
    }
    if (chc_type_kind(type) == CHC_NULLABLE) {
        nullable = true;
        type     = chc_type_child(type, 0);
    }
    if (chc_type_kind(type) == CHC_LOW_CARDINALITY) {
        type = chc_type_child(type, 0);
        /* ClickHouse nests Nullable inside LowCardinality */
        if (chc_type_kind(type) == CHC_NULLABLE) {
            nullable = true;
            type     = chc_type_child(type, 0);
        }
    }
    if (out_nullable) {
        *out_nullable = nullable;
    }
    return type;
}

/* Pack numeric precision and scale, scale holding the low 11 bits */
static inline int32
pgch__make_numeric_typmod(int precision, int scale) {
    return (int32)(((precision << 16) | (scale & 0x7ff)) + VARHDRSZ);
}

pgch_pg_type
pgch_pg_type_for(const chc_type* type, const char* what) {
    pgch_pg_type out = {
        .typmod = -1,
        .typid  = pgch_native_oid_for(type, what),
    };
    const chc_type* leaf = pgch_unwrap(type, &out.nullable);
    /* PostgreSQL keeps the element modifier on an array column, so reach the leaf */
    while (chc_type_kind(leaf) == CHC_ARRAY) {
        out.ndims++;
        leaf = pgch_unwrap(chc_type_child(leaf, 0), NULL);
    }

    switch (chc_type_kind(leaf)) {
    case CHC_DECIMAL32:
    case CHC_DECIMAL64:
    case CHC_DECIMAL128:
    case CHC_DECIMAL256:
    case CHC_DECIMAL512:
        out.typmod = pgch__make_numeric_typmod(
            chc_type_decimal_precision(leaf), chc_type_decimal_scale(leaf)
        );
        break;
    /* Integers wider than bigint take the fewest digits spanning their range */
    case CHC_UINT64:
        out.typmod = pgch__make_numeric_typmod(20, 0);
        break;
    case CHC_INT128:
    case CHC_UINT128:
        out.typmod = pgch__make_numeric_typmod(39, 0);
        break;
    case CHC_INT256:
        out.typmod = pgch__make_numeric_typmod(77, 0);
        break;
    case CHC_UINT256:
        out.typmod = pgch__make_numeric_typmod(78, 0);
        break;
    case CHC_INT512:
        out.typmod = pgch__make_numeric_typmod(154, 0);
        break;
    case CHC_UINT512:
        out.typmod = pgch__make_numeric_typmod(155, 0);
        break;
    case CHC_DATETIME64:
        out.typmod    = Min(chc_type_datetime64_scale(leaf), MAX_TIMESTAMP_PRECISION);
        out.truncated = out.typmod < chc_type_datetime64_scale(leaf);
        break;
    case CHC_TIME64:
        out.typmod    = Min(chc_type_datetime64_scale(leaf), MAX_TIME_PRECISION);
        out.truncated = out.typmod < chc_type_datetime64_scale(leaf);
        break;
    /* PostgreSQL interval stops at microsecond */
    case CHC_INTERVAL:
        out.truncated = chc_type_interval_unit(leaf) == CHC_INTERVAL_NANOSECOND;
        break;
    /* Map, Nested, QBit and multi-geometry types add a PostgreSQL array dimension */
    case CHC_MAP:
    case CHC_NESTED:
    case CHC_POLYGON:
    case CHC_MULTI_LINE_STRING:
    case CHC_MULTI_POINT:
    case CHC_QBIT:
        out.ndims++;
        break;
    /* MultiPolygon holds rings one layer deeper, both reaching polygon */
    case CHC_MULTI_POLYGON:
        out.ndims += 2;
        break;
    default:
        break;
    }
    return out;
}

bool
pgch_pg_type_is_column(pgch_pg_type type) {
    return OidIsValid(type.typid) && get_typtype(type.typid) != TYPTYPE_PSEUDO;
}

/* ---- PG type -> CH type name ---------------------------------------- */

const chc_block_opts pgch_block_opts_local = {};

char*
pgch_session_timezone(void) {
    long gmtoff;

    if (!pg_get_timezone_offset(session_timezone, &gmtoff)) {
        return pstrdup(pg_get_timezone_name(session_timezone));
    }
    /*
     * ClickHouse rejects POSIX names PostgreSQL gives offsets, like <-07>+07,
     * and takes fixed offsets of whole quarter hours within 14 hours
     */
    if (gmtoff == 0) {
        return pstrdup("UTC");
    }
    long abs = labs(gmtoff);
    if (abs % (15 * SECS_PER_MINUTE) != 0 || abs > 14 * SECS_PER_HOUR) {
        pgch_errorf(
            ERRCODE_INVALID_PARAMETER_VALUE,
            "time zone \"%s\" has no ClickHouse equivalent",
            pg_get_timezone_name(session_timezone)
        );
    }
    return psprintf(
        "Fixed/UTC%c%02ld:%02ld:00",
        gmtoff < 0 ? '-' : '+',
        abs / SECS_PER_HOUR,
        abs % SECS_PER_HOUR / SECS_PER_MINUTE
    );
}

static bool
pgch__numeric_typmod(int32 typmod, int* precision, int* scale) {
    if (typmod < (int32)VARHDRSZ) {
        return false;
    }
    *precision = (int)(((typmod - VARHDRSZ) >> 16) & 0xffff);
#if PG_VERSION_NUM >= 150000
    /* PostgreSQL 15 stores signed numeric scale with a 1024 bias */
    *scale = (int)((((typmod - VARHDRSZ) & 0x7ff) ^ 1024) - 1024);
#else
    *scale = (int)((typmod - VARHDRSZ) & 0xffff);
#endif
    return true;
}

static const char*
pgch__ch_scalar(Oid typid, int32 typmod, const pgch_type_opts* opts) {
    switch (typid) {
    case BOOLOID:
        return "Bool";
    case INT2OID:
        return "Int16";
    case INT4OID:
        return "Int32";
    case INT8OID:
        return "Int64";
    case OIDOID:
        return "UInt32";
    case XID8OID:
#if PG_VERSION_NUM >= 190000
    case OID8OID:
#endif
        return "UInt64";
    case FLOAT4OID:
        return "Float32";
    case FLOAT8OID:
        return "Float64";
    case NUMERICOID: {
        int precision, scale;

        /* ClickHouse Decimal supports up to 76 digits and no negative scale */
        if (pgch__numeric_typmod(typmod, &precision, &scale) && precision >= 1 &&
            precision <= 76 && scale >= 0 && scale <= precision) {
            return psprintf("Decimal(%d,%d)", precision, scale);
        }
        return opts->numeric_as_string ? NULL : "Decimal256(38)";
    }
    case UUIDOID:
        return "UUID";
    case POINTOID:
        /* ClickHouse Point is Tuple(Float64, Float64), same as PostgreSQL */
        return "Point";
    case LSEGOID:
        /* ClickHouse has no two-point line type, so a LineString of two */
        return "LineString";
    case PATHOID:
        /* A closed path repeats its first point, as a closed GeoJSON line */
        return "LineString";
    case POLYGONOID:
        /* Ring is a point list closed implicitly, as PostgreSQL polygon is */
        return "Ring";
    case BOXOID:
        /* PostgreSQL sorts the corners, so high and low, not first and second */
        return "Tuple(high Point, low Point)";
    case CIRCLEOID:
        return "Tuple(center Point, radius Float64)";
    case LINEOID:
        /* PostgreSQL line is the equation Ax + By + C = 0 */
        return "Tuple(a Float64, b Float64, c Float64)";
    case DATEOID:
        /* ClickHouse Date cannot represent dates before 1970 */
        return "Date32";
    /* Default PostgreSQL time and timestamp precision is six decimal places */
    case TIMEOID:
        return psprintf("Time64(%d)", typmod >= 0 ? typmod : 6);
    case TIMESTAMPOID:
        return psprintf("DateTime64(%d)", typmod >= 0 ? typmod : 6);
    case TIMESTAMPTZOID:
        return psprintf("DateTime64(%d, 'UTC')", typmod >= 0 ? typmod : 6);
    case JSONOID:
    case JSONBOID:
        return opts->json_as_json ? "JSON" : NULL;
    default:
        /*
         * FixedString counts bytes while PostgreSQL character typmods count
         * characters. String also provides common representation for types
         * without matching Native column types
         */
        return NULL;
    }
}

bool
pgch_is_pgvector_type(Oid typid) {
    /* Callers ask about one column type at a time, so remember the last */
    static Oid last_typid;
    static bool last_result;

    if (typid < FirstNormalObjectId) {
        return false;
    }
    if (typid != last_typid) {
        HeapTuple tuple = SearchSysCache1(TYPEOID, ObjectIdGetDatum(typid));

        last_result = false;
        if (HeapTupleIsValid(tuple)) {
            if (strcmp(NameStr(((Form_pg_type)GETSTRUCT(tuple))->typname), "vector") ==
                0) {
                char* ext =
                    get_extension_name(getExtensionOfObject(TypeRelationId, typid));

                last_result = ext && strcmp(ext, "vector") == 0;
            }
            ReleaseSysCache(tuple);
        }
        last_typid = typid;
    }
    return last_result;
}

char*
pgch_ch_type_for(Oid typid, int32 typmod, bool notnull, const pgch_type_opts* opts) {
    static const pgch_type_opts defaults = {};

    if (!opts) {
        opts = &defaults;
    }
    typid = getBaseTypeAndTypmod(typid, &typmod);

    /* pgvector values hold float4 elements; like arrays, never Nullable */
    if (pgch_is_pgvector_type(typid)) {
        return pstrdup("Array(Float32)");
    }

    /*
     * Elements stay Nullable: PostgreSQL constrains the array, never its
     * elements, and ClickHouse rejects Nullable(Array)
     */
    Oid elemtype = get_element_type(typid);
    if (OidIsValid(elemtype)) {
        return psprintf("Array(%s)", pgch_ch_type_for(elemtype, typmod, false, opts));
    }

    const char* base = pgch__ch_scalar(typid, typmod, opts);
    if (!base) {
        if (opts->low_cardinality) {
            return psprintf(
                "LowCardinality(%s)", notnull ? "String" : "Nullable(String)"
            );
        }
        base = "String";
    }
    /*
     * ClickHouse rejects Nullable(JSON) since JSON already represents null,
     * and Nullable over an Array, which Ring and LineString are. An empty
     * ring or line stands in for NULL, as an empty array does
     */
    if (notnull || strcmp(base, "JSON") == 0 || strcmp(base, "Ring") == 0 ||
        strcmp(base, "LineString") == 0) {
        return pstrdup(base);
    }
    return psprintf("Nullable(%s)", base);
}

static bool
pgch__is_reserved(const char* name) {
    /* First letter c enters state c - 'a' */
    /* Then breadth first, edge i enters state i + 26, uppercase edge ends word */
    /* BEGIN RESERVED TRIE, regenerate via tools/regen_reserved_trie.sh */
    static const uint8_t first[] =
        "\000\001\001\004\005\007\011\011\011\012\012\012\012\012\015\015\016\016\020"
        "\022\026\026\027\030\030\030\030\031\032\034\035\036\037\040\041\042\044\045"
        "\046\047\050\051\052\053\054\055\056\057\060\061\062\062\063\064\065\066\067"
        "\070\070\071\072\073\074\074\074\075\076\077\100\101\102\103\104\104\105\106"
        "\107\107\110\111\111\112\112\113\113\114\115\115\116\117\120\121\121\122\122"
        "\122\123\123\124\125\126\126\126\127\130\131\132\133\133\134\135\136\137\140"
        "\141\142\142\142\142\142\143\144\145\146\147\150\150\150\151\152\153\154\154"
        "\154\154";
    static const uint8_t labels[] =
        "laouilnarnaoureoeoahorahLslnbssDlodFNTlocllmbePuleEusEtEsMeiLjuleElNEuNmtiEXn"
        "erucEenrnicsPTSSacttiiTYivnoETN";
    /* END RESERVED TRIE */
    unsigned state = ((unsigned char)name[0] | 32U) - 'a';

    if (state >= 26) {
        return false;
    }
    for (const unsigned char* p = (const unsigned char*)name + 1; *p; p++) {
        unsigned c = *p | 32U, edge = first[state];
        do {
            if (edge == first[state + 1]) {
                return false;
            }
        } while ((labels[edge++] | 32U) != c);
        state = edge + 25;
    }
    return state >= 26 && !(labels[state - 26] & 32U);
}

char*
pgch_quote_ch_ident(const char* name) {
    bool bare = name[0] != '\0';
    StringInfoData buf;

    for (const char* p = name; bare && *p; p++) {
        bare = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_' ||
               (p != name && *p >= '0' && *p <= '9');
    }
    if (bare && !pgch__is_reserved(name)) {
        return pstrdup(name);
    }

    initStringInfo(&buf);
    appendStringInfoChar(&buf, '"');
    for (const char* p = name; *p; p++) {
        /* ClickHouse quoted identifiers escape quotes and backslashes */
        if (*p == '"' || *p == '\\') {
            appendStringInfoChar(&buf, *p == '"' ? '"' : '\\');
        }
        appendStringInfoChar(&buf, *p);
    }
    appendStringInfoChar(&buf, '"');
    return buf.data;
}

char*
pgch_structure_from_tupdesc(TupleDesc desc, const pgch_type_opts* opts) {
    StringInfoData buf;

    initStringInfo(&buf);
    for (int i = 0; i < desc->natts; i++) {
        Form_pg_attribute a = TupleDescAttr(desc, i);

        if (!pgch_attr_is_streamed(a)) {
            continue;
        }
        if (buf.len) {
            appendStringInfoString(&buf, ", ");
        }
        appendStringInfo(
            &buf,
            "%s %s",
            pgch_quote_ch_ident(NameStr(a->attname)),
            pgch_ch_type_for(a->atttypid, a->atttypmod, a->attnotnull, opts)
        );
    }
    return buf.data;
}

/* ---- byte buffer ---------------------------------------------------- */

void
pgch_buf_reserve(pgch_buf* b, size_t need) {
    if (need <= b->cap) {
        return;
    }
    size_t ncap = b->cap ? b->cap : 64;

    while (ncap < need) {
        ncap = ncap > SIZE_MAX / 2 ? need : ncap * 2;
    }
    b->data = b->data ? repalloc_huge(b->data, ncap)
                      : MemoryContextAllocHuge(CurrentMemoryContext, ncap);
    b->cap  = ncap;
}

void
pgch_buf_append(pgch_buf* b, const void* src, size_t n) {
    pgch_buf_reserve(b, b->len + n);
    if (src && n) {
        memcpy(b->data + b->len, src, n);
    }
    b->len += n;
}

void
pgch_buf_append_zero(pgch_buf* b, size_t n) {
    pgch_buf_reserve(b, b->len + n);
    memset(b->data + b->len, 0, n);
    b->len += n;
}

void
pgch_buf_reset(pgch_buf* b) {
    b->len = 0;
}

static int
pgch__buf_write(
    void* ud,
    const void* buf,
    size_t len,
    chc_err* err pg_attribute_unused()
) {
    pgch_buf_append((pgch_buf*)ud, buf, len);
    return CHC_OK;
}

void
pgch_buf_io(pgch_buf* b, chc_io* out_io) {
    *out_io = (chc_io){ .ud = b, .write = pgch__buf_write };
}

#endif /* PGCH_IMPLEMENTATION */

#ifdef __cplusplus
}
#endif

#endif /* PG_CLICKHOUSE_H */
