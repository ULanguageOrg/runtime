/*
 * u_dataframe.h — columnar dataframes: UColumn (I32 / F64 / STR / BOOL
 * typed arrays) and UDataframe (named columns, shared row count), with
 * construction, select, head, filter by boolean mask, sort, with_column,
 * a text table, packing into a Tree, and CSV parsing.
 *
 * Extracted from _recovered/webserver-build-2026-09-17/u_runtime-15057.h
 * (lines 8117-8700, the release_25 runtime) on 2026-10-05. The working
 * tree's runtime/ml/u_nn.h already carries six dataframe EXTENSIONS --
 * groupby_agg, drop, count, unique, sample, join -- behind #ifdef
 * U_DATAFRAME, written against this base, which had been lost from the
 * tree; this header defines U_DATAFRAME so they compile again. (The
 * compiler's copy compiler/u2c/runtime/ml/u_dataframe.h is a different,
 * df_* API and is unrelated.)
 * CHANGED: the CSV header parser stops at 64 columns (its buffer size)
 * instead of writing past the stack array.
 * Tested by tests/runtime/test_u_extras.c.
 */
#ifndef U_DATAFRAME_H
#define U_DATAFRAME_H
#define U_DATAFRAME 1

/* ── Dataframe — columnar typed arrays ─────────────────────────────────
 *
 * UColumn: a contiguous typed array (one column of a dataframe).
 * UDataframe: a collection of named columns with a shared row count.
 *
 * Storage is column-major (each column is a flat array). Column types:
 *   U_COL_I32  — int32_t*   (U's I)
 *   U_COL_F64  — double*    (U's N)
 *   U_COL_STR  — char**     (U's S — array of string pointers)
 *   U_COL_BOOL — uint8_t*   (U's B — 0/1 per row)
 *
 * Columns are 64-byte aligned for SIMD. Dataframes are refcounted.
 * ──────────────────────────────────────────────────────────────────── */

typedef enum {
    U_COL_I32  = 1,
    U_COL_F64  = 2,
    U_COL_STR  = 3,
    U_COL_BOOL = 4,
} UColType;

typedef struct UColumn {
    URcHeader header;
    UColType  dtype;
    int32_t   length;
    int32_t   capacity;
    union {
        int32_t* i32;
        double*  f64;
        char**   str;
        uint8_t* boo;
    } data;
} UColumn;

typedef struct UDfCol {
    char*    name;
    UColumn* col;
} UDfCol;

typedef struct UDataframe {
    URcHeader header;
    int32_t   num_cols;
    int32_t   num_rows;
    int32_t   col_cap;
    UDfCol*   cols;      /* array of {name, column} pairs */
} UDataframe;

typedef struct UGroupedFrame {
    URcHeader   header;
    UDataframe* source;
    char**      group_cols;
    int32_t     num_group_cols;
} UGroupedFrame;

/* ── Column constructors ────────────────────────────────────────────── */

static inline UColumn* u_column_new(UColType dtype, int32_t cap) {
    UColumn* c = (UColumn*)u_alloc(sizeof(UColumn));
    c->header.type_id = 100; /* Column type_id */
    c->dtype    = dtype;
    c->length   = 0;
    c->capacity = cap > 0 ? cap : 16;
    size_t elem_sz = 0;
    switch (dtype) {
        case U_COL_I32:  elem_sz = sizeof(int32_t); break;
        case U_COL_F64:  elem_sz = sizeof(double);  break;
        case U_COL_STR:  elem_sz = sizeof(char*);   break;
        case U_COL_BOOL: elem_sz = sizeof(uint8_t); break;
    }
    /* 64-byte aligned allocation for SIMD */
    size_t bytes = (size_t)c->capacity * elem_sz;
    bytes = (bytes + 63) & ~(size_t)63;
    c->data.i32 = (int32_t*)calloc(1, bytes);
    return c;
}

static inline UColumn* u_column_new_I(int32_t cap) { return u_column_new(U_COL_I32, cap); }
static inline UColumn* u_column_new_N(int32_t cap) { return u_column_new(U_COL_F64, cap); }
static inline UColumn* u_column_new_S(int32_t cap) { return u_column_new(U_COL_STR, cap); }
static inline UColumn* u_column_new_B(int32_t cap) { return u_column_new(U_COL_BOOL, cap); }

/* ── Column push ────────────────────────────────────────────────────── */

static inline void _u_col_grow(UColumn* c, size_t elem_sz) {
    if (c->length < c->capacity) return;
    c->capacity = c->capacity * 2;
    size_t bytes = (size_t)c->capacity * elem_sz;
    bytes = (bytes + 63) & ~(size_t)63;
    c->data.i32 = (int32_t*)realloc(c->data.i32, bytes);
}

static inline void u_column_push_I(UColumn* c, int32_t v) {
    _u_col_grow(c, sizeof(int32_t));
    c->data.i32[c->length++] = v;
}
static inline void u_column_push_N(UColumn* c, double v) {
    _u_col_grow(c, sizeof(double));
    c->data.f64[c->length++] = v;
}
static inline void u_column_push_S(UColumn* c, const char* v) {
    _u_col_grow(c, sizeof(char*));
    c->data.str[c->length++] = v ? strdup(v) : NULL;
}
static inline void u_column_push_B(UColumn* c, uint8_t v) {
    _u_col_grow(c, sizeof(uint8_t));
    c->data.boo[c->length++] = v;
}

/* ── Column get ─────────────────────────────────────────────────────── */

static inline int32_t u_column_get_I(const UColumn* c, int32_t i) { return c->data.i32[i]; }
static inline double  u_column_get_N(const UColumn* c, int32_t i) { return c->data.f64[i]; }
static inline char*   u_column_get_S(const UColumn* c, int32_t i) { return c->data.str[i]; }
static inline uint8_t u_column_get_B(const UColumn* c, int32_t i) { return c->data.boo[i]; }

/* ── Column aggregation ─────────────────────────────────────────────── */

static inline int64_t u_column_sum_I(const UColumn* c) {
    int64_t s = 0;
    for (int32_t i = 0; i < c->length; i++) s += c->data.i32[i];
    return s;
}
static inline double u_column_sum_N(const UColumn* c) {
    double s = 0.0;
    for (int32_t i = 0; i < c->length; i++) s += c->data.f64[i];
    return s;
}
static inline double u_column_mean_I(const UColumn* c) {
    return c->length > 0 ? (double)u_column_sum_I(c) / c->length : 0.0;
}
static inline double u_column_mean_N(const UColumn* c) {
    return c->length > 0 ? u_column_sum_N(c) / c->length : 0.0;
}
static inline int32_t u_column_min_I(const UColumn* c) {
    if (c->length == 0) return 0;
    int32_t m = c->data.i32[0];
    for (int32_t i = 1; i < c->length; i++) if (c->data.i32[i] < m) m = c->data.i32[i];
    return m;
}
static inline int32_t u_column_max_I(const UColumn* c) {
    if (c->length == 0) return 0;
    int32_t m = c->data.i32[0];
    for (int32_t i = 1; i < c->length; i++) if (c->data.i32[i] > m) m = c->data.i32[i];
    return m;
}
static inline double u_column_min_N(const UColumn* c) {
    if (c->length == 0) return 0.0;
    double m = c->data.f64[0];
    for (int32_t i = 1; i < c->length; i++) if (c->data.f64[i] < m) m = c->data.f64[i];
    return m;
}
static inline double u_column_max_N(const UColumn* c) {
    if (c->length == 0) return 0.0;
    double m = c->data.f64[0];
    for (int32_t i = 1; i < c->length; i++) if (c->data.f64[i] > m) m = c->data.f64[i];
    return m;
}

/* ── Column arithmetic (element-wise, returns new column) ───────────── */

static inline UColumn* u_column_add_I(const UColumn* a, const UColumn* b) {
    int32_t n = a->length < b->length ? a->length : b->length;
    UColumn* r = u_column_new_I(n);
    for (int32_t i = 0; i < n; i++) r->data.i32[i] = a->data.i32[i] + b->data.i32[i];
    r->length = n;
    return r;
}
static inline UColumn* u_column_sub_I(const UColumn* a, const UColumn* b) {
    int32_t n = a->length < b->length ? a->length : b->length;
    UColumn* r = u_column_new_I(n);
    for (int32_t i = 0; i < n; i++) r->data.i32[i] = a->data.i32[i] - b->data.i32[i];
    r->length = n;
    return r;
}
static inline UColumn* u_column_mul_scalar_I(const UColumn* c, int32_t s) {
    UColumn* r = u_column_new_I(c->length);
    for (int32_t i = 0; i < c->length; i++) r->data.i32[i] = c->data.i32[i] * s;
    r->length = c->length;
    return r;
}
static inline UColumn* u_column_mul_scalar_N(const UColumn* c, double s) {
    UColumn* r = u_column_new_N(c->length);
    for (int32_t i = 0; i < c->length; i++) r->data.f64[i] = c->data.f64[i] * s;
    r->length = c->length;
    return r;
}
static inline UColumn* u_column_div_scalar_N(const UColumn* c, double s) {
    UColumn* r = u_column_new_N(c->length);
    for (int32_t i = 0; i < c->length; i++) r->data.f64[i] = c->data.f64[i] / s;
    r->length = c->length;
    return r;
}

/* ── Column comparison (returns boolean column) ─────────────────────── */

static inline UColumn* u_column_gt_I(const UColumn* c, int32_t v) {
    UColumn* r = u_column_new_B(c->length);
    for (int32_t i = 0; i < c->length; i++) r->data.boo[i] = c->data.i32[i] > v ? 1 : 0;
    r->length = c->length;
    return r;
}
static inline UColumn* u_column_lt_I(const UColumn* c, int32_t v) {
    UColumn* r = u_column_new_B(c->length);
    for (int32_t i = 0; i < c->length; i++) r->data.boo[i] = c->data.i32[i] < v ? 1 : 0;
    r->length = c->length;
    return r;
}
static inline UColumn* u_column_eq_I(const UColumn* c, int32_t v) {
    UColumn* r = u_column_new_B(c->length);
    for (int32_t i = 0; i < c->length; i++) r->data.boo[i] = c->data.i32[i] == v ? 1 : 0;
    r->length = c->length;
    return r;
}

/* ── Dataframe constructors ─────────────────────────────────────────── */

static inline UDataframe* u_dataframe_new(void) {
    UDataframe* df = (UDataframe*)u_alloc(sizeof(UDataframe));
    df->header.type_id = 101; /* Dataframe type_id */
    df->num_cols = 0;
    df->num_rows = 0;
    df->col_cap  = 8;
    df->cols = (UDfCol*)calloc(df->col_cap, sizeof(UDfCol));
    return df;
}

static inline void u_dataframe_add_column(UDataframe* df, const char* name, UColumn* col) {
    if (df->num_cols >= df->col_cap) {
        df->col_cap *= 2;
        df->cols = (UDfCol*)realloc(df->cols, df->col_cap * sizeof(UDfCol));
    }
    df->cols[df->num_cols].name = strdup(name);
    df->cols[df->num_cols].col  = col;
    df->num_cols++;
    if (col->length > df->num_rows) df->num_rows = col->length;
}

static inline UColumn* u_dataframe_get_column(const UDataframe* df, const char* name) {
    for (int32_t i = 0; i < df->num_cols; i++) {
        if (strcmp(df->cols[i].name, name) == 0) return df->cols[i].col;
    }
    return NULL;
}

/* ── Dataframe.select — keep only named columns ─────────────────────── */

static inline UDataframe* u_dataframe_select(const UDataframe* df, const char** names, int32_t n) {
    UDataframe* r = u_dataframe_new();
    for (int32_t i = 0; i < n; i++) {
        UColumn* c = u_dataframe_get_column(df, names[i]);
        if (c) u_dataframe_add_column(r, names[i], c);
    }
    return r;
}

/* ── Dataframe.head — first n rows ──────────────────────────────────── */

static inline UDataframe* u_dataframe_head(const UDataframe* df, int32_t n) {
    if (n > df->num_rows) n = df->num_rows;
    UDataframe* r = u_dataframe_new();
    for (int32_t ci = 0; ci < df->num_cols; ci++) {
        UColumn* src = df->cols[ci].col;
        UColumn* dst = u_column_new(src->dtype, n);
        size_t elem_sz = 0;
        switch (src->dtype) {
            case U_COL_I32:  elem_sz = sizeof(int32_t); break;
            case U_COL_F64:  elem_sz = sizeof(double);  break;
            case U_COL_STR:  elem_sz = sizeof(char*);   break;
            case U_COL_BOOL: elem_sz = sizeof(uint8_t); break;
        }
        memcpy(dst->data.i32, src->data.i32, (size_t)n * elem_sz);
        if (src->dtype == U_COL_STR) {
            for (int32_t i = 0; i < n; i++) dst->data.str[i] = src->data.str[i] ? strdup(src->data.str[i]) : NULL;
        }
        dst->length = n;
        u_dataframe_add_column(r, df->cols[ci].name, dst);
    }
    return r;
}

/* ── Dataframe.filter — keep rows where mask is true ────────────────── */

static inline UDataframe* u_dataframe_filter_mask(const UDataframe* df, const UColumn* mask) {
    /* Count true values */
    int32_t count = 0;
    for (int32_t i = 0; i < mask->length && i < df->num_rows; i++)
        if (mask->data.boo[i]) count++;
    
    UDataframe* r = u_dataframe_new();
    for (int32_t ci = 0; ci < df->num_cols; ci++) {
        UColumn* src = df->cols[ci].col;
        UColumn* dst = u_column_new(src->dtype, count);
        int32_t j = 0;
        for (int32_t i = 0; i < mask->length && i < src->length; i++) {
            if (!mask->data.boo[i]) continue;
            switch (src->dtype) {
                case U_COL_I32:  dst->data.i32[j] = src->data.i32[i]; break;
                case U_COL_F64:  dst->data.f64[j] = src->data.f64[i]; break;
                case U_COL_STR:  dst->data.str[j] = src->data.str[i] ? strdup(src->data.str[i]) : NULL; break;
                case U_COL_BOOL: dst->data.boo[j] = src->data.boo[i]; break;
            }
            j++;
        }
        dst->length = j;
        u_dataframe_add_column(r, df->cols[ci].name, dst);
    }
    return r;
}

/* ── Dataframe.sort — sort by a column ──────────────────────────────── */

static int32_t* _u_df_sort_idx = NULL;
static int     _u_df_sort_desc = 0;
static inline int _u_df_sort_cmp_I(const void* a, const void* b) {
    int32_t ia = *(const int32_t*)a, ib = *(const int32_t*)b;
    int32_t va = _u_df_sort_idx[ia], vb = _u_df_sort_idx[ib]; /* actually stored separately */
    return _u_df_sort_desc ? (vb - va) : (va - vb);
}

static inline UDataframe* u_dataframe_sort(const UDataframe* df, const char* col_name, int desc) {
    UColumn* key = u_dataframe_get_column(df, col_name);
    if (!key || key->dtype != U_COL_I32) return (UDataframe*)df; /* only i32 sort for now */
    
    int32_t n = df->num_rows;
    int32_t* order = (int32_t*)malloc(n * sizeof(int32_t));
    for (int32_t i = 0; i < n; i++) order[i] = i;
    
    /* Simple insertion sort (stable, fine for <10K rows) */
    for (int32_t i = 1; i < n; i++) {
        int32_t tmp = order[i];
        int32_t val = key->data.i32[tmp];
        int32_t j = i - 1;
        while (j >= 0) {
            int32_t cmp = desc ? (key->data.i32[order[j]] < val) : (key->data.i32[order[j]] > val);
            if (!cmp) break;
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = tmp;
    }
    
    /* Build reordered dataframe */
    UDataframe* r = u_dataframe_new();
    for (int32_t ci = 0; ci < df->num_cols; ci++) {
        UColumn* src = df->cols[ci].col;
        UColumn* dst = u_column_new(src->dtype, n);
        for (int32_t i = 0; i < n; i++) {
            int32_t si = order[i];
            switch (src->dtype) {
                case U_COL_I32:  dst->data.i32[i] = src->data.i32[si]; break;
                case U_COL_F64:  dst->data.f64[i] = src->data.f64[si]; break;
                case U_COL_STR:  dst->data.str[i] = src->data.str[si] ? strdup(src->data.str[si]) : NULL; break;
                case U_COL_BOOL: dst->data.boo[i] = src->data.boo[si]; break;
            }
        }
        dst->length = n;
        u_dataframe_add_column(r, df->cols[ci].name, dst);
    }
    free(order);
    return r;
}

/* ── Dataframe.with_column — add/replace a column ───────────────────── */

static inline UDataframe* u_dataframe_with_column(const UDataframe* df, const char* name, UColumn* col) {
    UDataframe* r = u_dataframe_new();
    int replaced = 0;
    for (int32_t i = 0; i < df->num_cols; i++) {
        if (strcmp(df->cols[i].name, name) == 0) {
            u_dataframe_add_column(r, name, col);
            replaced = 1;
        } else {
            u_dataframe_add_column(r, df->cols[i].name, df->cols[i].col);
        }
    }
    if (!replaced) u_dataframe_add_column(r, name, col);
    return r;
}

/* ── Dataframe.__string__ — table-formatted output ──────────────────── */

static inline char* u_dataframe_to_table(const UDataframe* df) {
    if (!df || df->num_cols == 0) return strdup("(empty dataframe)");
    
    int32_t max_rows = df->num_rows < 20 ? df->num_rows : 20;
    
    /* Calculate column widths */
    int32_t* widths = (int32_t*)calloc(df->num_cols, sizeof(int32_t));
    for (int32_t c = 0; c < df->num_cols; c++) {
        widths[c] = (int32_t)strlen(df->cols[c].name);
    }
    
    /* Measure data widths */
    char buf[64];
    for (int32_t c = 0; c < df->num_cols; c++) {
        UColumn* col = df->cols[c].col;
        for (int32_t r = 0; r < max_rows && r < col->length; r++) {
            int32_t w = 0;
            switch (col->dtype) {
                case U_COL_I32:  w = snprintf(buf, 64, "%d", col->data.i32[r]); break;
                case U_COL_F64:  w = snprintf(buf, 64, "%g", col->data.f64[r]); break;
                case U_COL_STR:  w = col->data.str[r] ? (int32_t)strlen(col->data.str[r]) : 4; break;
                case U_COL_BOOL: w = col->data.boo[r] ? 4 : 5; break;
            }
            if (w > widths[c]) widths[c] = w;
        }
    }
    
    /* Build output */
    size_t cap = 4096;
    char* out = (char*)malloc(cap);
    size_t pos = 0;
    
    #define TCAT(...) do { pos += snprintf(out + pos, cap - pos, __VA_ARGS__); } while(0)
    
    /* Header separator */
    for (int32_t c = 0; c < df->num_cols; c++) {
        TCAT("%s", c == 0 ? "\xe2\x94\x8c" : "\xe2\x94\xac"); /* ┌ or ┬ */
        for (int32_t i = 0; i < widths[c] + 2; i++) TCAT("\xe2\x94\x80"); /* ─ */
    }
    TCAT("\xe2\x94\x90\n"); /* ┐ */
    
    /* Column names */
    for (int32_t c = 0; c < df->num_cols; c++) {
        TCAT("\xe2\x94\x82 %-*s ", widths[c], df->cols[c].name); /* │ */
    }
    TCAT("\xe2\x94\x82\n"); /* │ */
    
    /* Header/data separator */
    for (int32_t c = 0; c < df->num_cols; c++) {
        TCAT("%s", c == 0 ? "\xe2\x94\x9c" : "\xe2\x94\xbc"); /* ├ or ┼ */
        for (int32_t i = 0; i < widths[c] + 2; i++) TCAT("\xe2\x94\x80"); /* ─ */
    }
    TCAT("\xe2\x94\xa4\n"); /* ┤ */
    
    /* Data rows */
    for (int32_t r = 0; r < max_rows; r++) {
        for (int32_t c = 0; c < df->num_cols; c++) {
            UColumn* col = df->cols[c].col;
            TCAT("\xe2\x94\x82 "); /* │ */
            switch (col->dtype) {
                case U_COL_I32:  TCAT("%*d ", widths[c], col->data.i32[r]); break;
                case U_COL_F64:  TCAT("%*g ", widths[c], col->data.f64[r]); break;
                case U_COL_STR:  TCAT("%-*s ", widths[c], col->data.str[r] ? col->data.str[r] : "none"); break;
                case U_COL_BOOL: TCAT("%-*s ", widths[c], col->data.boo[r] ? "true" : "false"); break;
            }
        }
        TCAT("\xe2\x94\x82\n"); /* │ */
    }
    
    /* Footer separator */
    for (int32_t c = 0; c < df->num_cols; c++) {
        TCAT("%s", c == 0 ? "\xe2\x94\x94" : "\xe2\x94\xb4"); /* └ or ┴ */
        for (int32_t i = 0; i < widths[c] + 2; i++) TCAT("\xe2\x94\x80"); /* ─ */
    }
    TCAT("\xe2\x94\x98\n"); /* ┘ */
    
    if (df->num_rows > max_rows) {
        TCAT("... %d more rows\n", df->num_rows - max_rows);
    }
    TCAT("%d rows x %d columns\n", df->num_rows, df->num_cols);
    
    #undef TCAT
    free(widths);
    return out;
}

/* ── Dataframe.__pack__ — Tree serialization ────────────────────────── */

static inline UTree* u_dataframe_pack(const UDataframe* df) {
    UTree* t = u_tree_new(U_TREE_NODE);
    if (!df) return t;
    
    UTree* cols = u_tree_new(U_TREE_NODE);
    for (int32_t c = 0; c < df->num_cols; c++) {
        UColumn* col = df->cols[c].col;
        UTree* arr = u_tree_new(U_TREE_NODE);
        for (int32_t r = 0; r < col->length; r++) {
            char idx[16]; snprintf(idx, 16, "%d", r);
            switch (col->dtype) {
                case U_COL_I32:  u_tree_set(arr, idx, u_tree_int(col->data.i32[r])); break;
                case U_COL_F64:  u_tree_set(arr, idx, u_tree_num(col->data.f64[r])); break;
                case U_COL_STR:  u_tree_set(arr, idx, u_tree_str(col->data.str[r])); break;
                case U_COL_BOOL: u_tree_set(arr, idx, u_tree_bool(col->data.boo[r])); break;
            }
        }
        u_tree_set(cols, df->cols[c].name, arr);
    }
    u_tree_set(t, "columns", cols);
    u_tree_set(t, "rows", u_tree_int(df->num_rows));
    u_tree_set(t, "cols", u_tree_int(df->num_cols));
    return t;
}

/* ── CSV parser — streaming, allocates columns incrementally ────────── */

static inline UDataframe* u_dataframe_from_csv_string(const char* csv) {
    if (!csv || !*csv) return u_dataframe_new();
    
    UDataframe* df = u_dataframe_new();
    
    /* Parse header line */
    const char* p = csv;
    int32_t ncols = 0;
    char header_names[64][128];
    
    while (*p && *p != '\n' && *p != '\r') {
        if (ncols == 64) {   /* CHANGED: header_names has 64 slots; a 65th column overflowed the stack */
            while (*p && *p != '\n' && *p != '\r') p++;
            break;
        }
        char* dest = header_names[ncols];
        int32_t di = 0;
        while (*p && *p != ',' && *p != '\n' && *p != '\r' && di < 126) {
            if (*p == '"') { p++; continue; } /* skip quotes */
            dest[di++] = *p++;
        }
        dest[di] = 0;
        /* Trim whitespace */
        while (di > 0 && dest[di-1] == ' ') dest[--di] = 0;
        char* s = dest; while (*s == ' ') s++;
        if (s != dest) memmove(dest, s, strlen(s) + 1);
        ncols++;
        if (*p == ',') p++;
    }
    if (*p == '\r') p++;
    if (*p == '\n') p++;
    
    /* Create columns — initially all as string, detect types later */
    UColumn** cols = (UColumn**)calloc(ncols, sizeof(UColumn*));
    for (int32_t i = 0; i < ncols; i++) cols[i] = u_column_new_S(64);
    
    /* Parse data rows */
    while (*p) {
        if (*p == '\n' || *p == '\r') { p++; continue; }
        for (int32_t ci = 0; ci < ncols && *p && *p != '\n'; ci++) {
            char val[1024];
            int32_t vi = 0;
            int in_quote = 0;
            while (*p && vi < 1022) {
                if (*p == '"') { in_quote = !in_quote; p++; continue; }
                if (!in_quote && (*p == ',' || *p == '\n' || *p == '\r')) break;
                val[vi++] = *p++;
            }
            val[vi] = 0;
            u_column_push_S(cols[ci], val);
            if (*p == ',') p++;
        }
        if (*p == '\r') p++;
        if (*p == '\n') p++;
    }
    
    /* Type detection: try converting string columns to int or float */
    for (int32_t ci = 0; ci < ncols; ci++) {
        UColumn* sc = cols[ci];
        if (sc->length == 0) { u_dataframe_add_column(df, header_names[ci], sc); continue; }
        
        /* Check if all values are integers */
        int all_int = 1, all_num = 1;
        for (int32_t r = 0; r < sc->length && (all_int || all_num); r++) {
            char* s = sc->data.str[r];
            if (!s || !*s) continue;
            char* end;
            strtol(s, &end, 10);
            if (*end != 0) all_int = 0;
            strtod(s, &end);
            if (*end != 0) all_num = 0;
        }
        
        if (all_int) {
            UColumn* ic = u_column_new_I(sc->length);
            for (int32_t r = 0; r < sc->length; r++) ic->data.i32[r] = sc->data.str[r] ? atoi(sc->data.str[r]) : 0;
            ic->length = sc->length;
            u_dataframe_add_column(df, header_names[ci], ic);
        } else if (all_num) {
            UColumn* nc = u_column_new_N(sc->length);
            for (int32_t r = 0; r < sc->length; r++) nc->data.f64[r] = sc->data.str[r] ? atof(sc->data.str[r]) : 0.0;
            nc->length = sc->length;
            u_dataframe_add_column(df, header_names[ci], nc);
        } else {
            u_dataframe_add_column(df, header_names[ci], sc);
        }
    }
    
    free(cols);
    return df;
}

#endif /* U_DATAFRAME_H */
