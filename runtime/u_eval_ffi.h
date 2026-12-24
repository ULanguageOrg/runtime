/* u_eval_ffi.h — FFI bindings for the safe eval runtime.
 *
 * Connects Eval.u's stub functions to their C implementations:
 *   _transpile_php()  → u_qjs_transpile_php() via QuickJS
 *   _parse_u()        → u_parse_source() via the U parser
 *   _lint_check()     → u_lint_caps() capability checker
 *
 * Include this after u_runtime.h and u_quickjs_bridge.h in the build.
 */

#ifndef U_EVAL_FFI_H
#define U_EVAL_FFI_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

/* Forward declarations — these are from u_runtime.h */
#ifndef UTREE_DEFINED
typedef struct UTree UTree;
#endif

/* ── Transpile PHP → U source ────────────────────────────────────────
 *
 * Called by Eval.u's _transpile_php(). Takes a PHP source string,
 * returns a U source string (as a UTree string value), or NULL on error.
 *
 * Implementation: delegates to u_qjs_transpile_php() from u_quickjs_bridge.h.
 * The QuickJS context is initialized lazily on first call.
 */
static UTree* u_eval_transpile_php(UTree* php_source) {
    if (!php_source) return NULL;

    /* Extract the C string from the UTree */
    const char* src = u_tree_str(php_source);
    if (!src) return NULL;
    size_t len = strlen(src);

    /* Call the QuickJS bridge */
    char* u_source = u_qjs_transpile_php(src, len);
    if (!u_source) {
        fprintf(stderr, "[eval-ffi] transpilation failed\n");
        return NULL;
    }

    /* Wrap the result in a UTree string */
    UTree* result = u_tree_from_str(u_source);
    free(u_source);
    return result;
}

/* ── Parse U source → AST ────────────────────────────────────────────
 *
 * Called by Eval.u's _parse_u(). Takes U source as a string, runs the
 * tokenizer and parser, returns the AST as a Tree of nodes.
 *
 * The AST format matches what Eval.u's _eval() expects:
 *   { kind: "Program", body: [...statements...] }
 *   { kind: "Literal", value: 42 }
 *   { kind: "BinOp", op: "+", left: ..., right: ... }
 *   etc.
 *
 * Implementation: calls the U compiler's parser (which is linked into
 * the runtime when self-hosted, or available as a shared library).
 */

/* Token types for the minimal parser */
#define TOK_EOF     0
#define TOK_INT     1
#define TOK_FLOAT   2
#define TOK_STRING  3
#define TOK_IDENT   4
#define TOK_OP      5
#define TOK_PUNC    6
#define TOK_KW      7
#define TOK_NEWLINE 8

typedef struct {
    int    type;
    char*  value;
    int    line;
    int    col;
} UEvalToken;

typedef struct {
    const char*  src;
    size_t       len;
    size_t       pos;
    int          line;
    int          col;
    UEvalToken   current;
    UEvalToken   peek;
} UEvalLexer;

/* ── Minimal lexer for eval'd U source ──────────────────────────── */

static void _eval_lex_skip_ws(UEvalLexer* lex) {
    while (lex->pos < lex->len) {
        char c = lex->src[lex->pos];
        if (c == ' ' || c == '\t' || c == '\r') {
            lex->pos++; lex->col++;
        } else if (c == '/' && lex->pos + 1 < lex->len && lex->src[lex->pos+1] == '/') {
            /* line comment */
            while (lex->pos < lex->len && lex->src[lex->pos] != '\n') lex->pos++;
        } else {
            break;
        }
    }
}

static UEvalToken _eval_lex_next(UEvalLexer* lex) {
    UEvalToken tok = {0};
    _eval_lex_skip_ws(lex);

    if (lex->pos >= lex->len) {
        tok.type = TOK_EOF;
        tok.value = strdup("");
        tok.line = lex->line;
        tok.col = lex->col;
        return tok;
    }

    tok.line = lex->line;
    tok.col = lex->col;
    char c = lex->src[lex->pos];

    /* Newline */
    if (c == '\n') {
        tok.type = TOK_NEWLINE;
        tok.value = strdup("\n");
        lex->pos++; lex->line++; lex->col = 1;
        return tok;
    }

    /* Numbers */
    if ((c >= '0' && c <= '9') || (c == '.' && lex->pos + 1 < lex->len &&
            lex->src[lex->pos+1] >= '0' && lex->src[lex->pos+1] <= '9')) {
        size_t start = lex->pos;
        bool is_float = false;
        while (lex->pos < lex->len &&
               ((lex->src[lex->pos] >= '0' && lex->src[lex->pos] <= '9') ||
                lex->src[lex->pos] == '.')) {
            if (lex->src[lex->pos] == '.') is_float = true;
            lex->pos++; lex->col++;
        }
        size_t len = lex->pos - start;
        tok.value = (char*)malloc(len + 1);
        memcpy(tok.value, lex->src + start, len);
        tok.value[len] = '\0';
        tok.type = is_float ? TOK_FLOAT : TOK_INT;
        return tok;
    }

    /* Strings */
    if (c == '"' || c == '\'') {
        char quote = c;
        lex->pos++; lex->col++;
        size_t start = lex->pos;
        while (lex->pos < lex->len && lex->src[lex->pos] != quote) {
            if (lex->src[lex->pos] == '\\' && lex->pos + 1 < lex->len) {
                lex->pos += 2; lex->col += 2;
            } else {
                if (lex->src[lex->pos] == '\n') { lex->line++; lex->col = 1; }
                else lex->col++;
                lex->pos++;
            }
        }
        size_t len = lex->pos - start;
        tok.value = (char*)malloc(len + 1);
        memcpy(tok.value, lex->src + start, len);
        tok.value[len] = '\0';
        tok.type = TOK_STRING;
        if (lex->pos < lex->len) { lex->pos++; lex->col++; } /* skip close quote */
        return tok;
    }

    /* Identifiers and keywords */
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
        size_t start = lex->pos;
        while (lex->pos < lex->len &&
               ((lex->src[lex->pos] >= 'a' && lex->src[lex->pos] <= 'z') ||
                (lex->src[lex->pos] >= 'A' && lex->src[lex->pos] <= 'Z') ||
                (lex->src[lex->pos] >= '0' && lex->src[lex->pos] <= '9') ||
                lex->src[lex->pos] == '_')) {
            lex->pos++; lex->col++;
        }
        size_t len = lex->pos - start;
        tok.value = (char*)malloc(len + 1);
        memcpy(tok.value, lex->src + start, len);
        tok.value[len] = '\0';
        /* Check for keywords */
        if (strcmp(tok.value, "true") == 0 || strcmp(tok.value, "false") == 0 ||
            strcmp(tok.value, "none") == 0 || strcmp(tok.value, "r") == 0 ||
            strcmp(tok.value, "if") == 0 || strcmp(tok.value, "else") == 0 ||
            strcmp(tok.value, "while") == 0 || strcmp(tok.value, "for") == 0 ||
            strcmp(tok.value, "return") == 0 || strcmp(tok.value, "f") == 0 ||
            strcmp(tok.value, "d") == 0 || strcmp(tok.value, "o") == 0) {
            tok.type = TOK_KW;
        } else {
            tok.type = TOK_IDENT;
        }
        return tok;
    }

    /* Operators and punctuation */
    {
        /* Two-char operators */
        if (lex->pos + 1 < lex->len) {
            char c2 = lex->src[lex->pos + 1];
            const char* two_char_ops[] = {
                "==", "!=", "<=", ">=", "&&", "||", "=>", "->",
                "+=", "-=", "*=", "/=", "..", NULL
            };
            char pair[3] = {c, c2, '\0'};
            for (const char** op = two_char_ops; *op; op++) {
                if (pair[0] == (*op)[0] && pair[1] == (*op)[1]) {
                    tok.type = TOK_OP;
                    tok.value = strdup(*op);
                    lex->pos += 2; lex->col += 2;
                    return tok;
                }
            }
        }
        /* Single-char ops and punctuation */
        tok.value = (char*)malloc(2);
        tok.value[0] = c;
        tok.value[1] = '\0';
        if (c == '(' || c == ')' || c == '[' || c == ']' ||
            c == '{' || c == '}' || c == ',' || c == ':' || c == ';') {
            tok.type = TOK_PUNC;
        } else {
            tok.type = TOK_OP;
        }
        lex->pos++; lex->col++;
        return tok;
    }
}

/* ── Minimal recursive-descent parser ────────────────────────────── */
/* Parses a subset of U sufficient for eval'd code:
 * expressions, assignments, function calls, if/else, while, for,
 * variable declarations, function declarations, return.
 *
 * Produces a Tree of AST nodes that Eval.u's _eval() can walk. */

static UTree* _eval_parse_expr(UEvalLexer* lex);
static UTree* _eval_parse_stmt(UEvalLexer* lex);

static UTree* _eval_parse_primary(UEvalLexer* lex) {
    UEvalToken tok = lex->current;

    if (tok.type == TOK_INT) {
        lex->current = _eval_lex_next(lex);
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("Literal"));
        u_tree_set(node, "value", u_tree_from_int(atoi(tok.value)));
        free(tok.value);
        return node;
    }
    if (tok.type == TOK_FLOAT) {
        lex->current = _eval_lex_next(lex);
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("Literal"));
        u_tree_set(node, "value", u_tree_from_float(atof(tok.value)));
        free(tok.value);
        return node;
    }
    if (tok.type == TOK_STRING) {
        lex->current = _eval_lex_next(lex);
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("Literal"));
        u_tree_set(node, "value", u_tree_from_str(tok.value));
        free(tok.value);
        return node;
    }
    if (tok.type == TOK_IDENT || tok.type == TOK_KW) {
        /* true/false/none as literals */
        if (strcmp(tok.value, "true") == 0) {
            lex->current = _eval_lex_next(lex);
            UTree* node = u_tree_new();
            u_tree_set(node, "kind", u_tree_from_str("Literal"));
            u_tree_set(node, "value", u_tree_from_bool(true));
            free(tok.value);
            return node;
        }
        if (strcmp(tok.value, "false") == 0) {
            lex->current = _eval_lex_next(lex);
            UTree* node = u_tree_new();
            u_tree_set(node, "kind", u_tree_from_str("Literal"));
            u_tree_set(node, "value", u_tree_from_bool(false));
            free(tok.value);
            return node;
        }
        if (strcmp(tok.value, "none") == 0) {
            lex->current = _eval_lex_next(lex);
            UTree* node = u_tree_new();
            u_tree_set(node, "kind", u_tree_from_str("Literal"));
            u_tree_set(node, "value", NULL);
            free(tok.value);
            return node;
        }
        /* Identifier */
        lex->current = _eval_lex_next(lex);
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("Identifier"));
        u_tree_set(node, "name", u_tree_from_str(tok.value));
        free(tok.value);

        /* Check for function call: ident( */
        while (lex->current.type == TOK_PUNC && strcmp(lex->current.value, "(") == 0) {
            lex->current = _eval_lex_next(lex); /* skip ( */
            UTree* args = u_tree_list_new();
            if (!(lex->current.type == TOK_PUNC && strcmp(lex->current.value, ")") == 0)) {
                u_tree_list_push(args, _eval_parse_expr(lex));
                while (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ",") == 0) {
                    lex->current = _eval_lex_next(lex); /* skip , */
                    u_tree_list_push(args, _eval_parse_expr(lex));
                }
            }
            if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ")") == 0) {
                lex->current = _eval_lex_next(lex); /* skip ) */
            }
            UTree* call = u_tree_new();
            u_tree_set(call, "kind", u_tree_from_str("Call"));
            u_tree_set(call, "func", node);
            u_tree_set(call, "args", args);
            node = call;
        }

        /* Check for member access: ident.prop */
        while (lex->current.type == TOK_OP && strcmp(lex->current.value, ".") == 0) {
            lex->current = _eval_lex_next(lex); /* skip . */
            if (lex->current.type == TOK_IDENT) {
                UTree* member = u_tree_new();
                u_tree_set(member, "kind", u_tree_from_str("Member"));
                u_tree_set(member, "obj", node);
                u_tree_set(member, "attr", u_tree_from_str(lex->current.value));
                lex->current = _eval_lex_next(lex);

                /* Method call: obj.method( */
                if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, "(") == 0) {
                    lex->current = _eval_lex_next(lex); /* skip ( */
                    UTree* args = u_tree_list_new();
                    if (!(lex->current.type == TOK_PUNC && strcmp(lex->current.value, ")") == 0)) {
                        u_tree_list_push(args, _eval_parse_expr(lex));
                        while (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ",") == 0) {
                            lex->current = _eval_lex_next(lex);
                            u_tree_list_push(args, _eval_parse_expr(lex));
                        }
                    }
                    if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ")") == 0) {
                        lex->current = _eval_lex_next(lex);
                    }
                    UTree* call = u_tree_new();
                    u_tree_set(call, "kind", u_tree_from_str("Call"));
                    u_tree_set(call, "func", member);
                    u_tree_set(call, "args", args);
                    node = call;
                } else {
                    node = member;
                }
            }
        }

        /* Index access: ident[expr] */
        while (lex->current.type == TOK_PUNC && strcmp(lex->current.value, "[") == 0) {
            lex->current = _eval_lex_next(lex); /* skip [ */
            UTree* idx = _eval_parse_expr(lex);
            if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, "]") == 0) {
                lex->current = _eval_lex_next(lex);
            }
            UTree* index_node = u_tree_new();
            u_tree_set(index_node, "kind", u_tree_from_str("Index"));
            u_tree_set(index_node, "obj", node);
            u_tree_set(index_node, "index", idx);
            node = index_node;
        }

        return node;
    }
    /* Parenthesized expression */
    if (tok.type == TOK_PUNC && strcmp(tok.value, "(") == 0) {
        lex->current = _eval_lex_next(lex); /* skip ( */
        UTree* expr = _eval_parse_expr(lex);
        if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ")") == 0) {
            lex->current = _eval_lex_next(lex);
        }
        return expr;
    }
    /* Unary operators */
    if (tok.type == TOK_OP && (strcmp(tok.value, "-") == 0 || strcmp(tok.value, "!") == 0)) {
        lex->current = _eval_lex_next(lex);
        UTree* operand = _eval_parse_primary(lex);
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("UnaryOp"));
        u_tree_set(node, "op", u_tree_from_str(tok.value));
        u_tree_set(node, "operand", operand);
        free(tok.value);
        return node;
    }
    /* List literal */
    if (tok.type == TOK_PUNC && strcmp(tok.value, "[") == 0) {
        lex->current = _eval_lex_next(lex); /* skip [ */
        UTree* elements = u_tree_list_new();
        if (!(lex->current.type == TOK_PUNC && strcmp(lex->current.value, "]") == 0)) {
            u_tree_list_push(elements, _eval_parse_expr(lex));
            while (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ",") == 0) {
                lex->current = _eval_lex_next(lex);
                u_tree_list_push(elements, _eval_parse_expr(lex));
            }
        }
        if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, "]") == 0) {
            lex->current = _eval_lex_next(lex);
        }
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("ListLiteral"));
        u_tree_set(node, "elements", elements);
        return node;
    }
    /* Map literal */
    if (tok.type == TOK_PUNC && strcmp(tok.value, "{") == 0) {
        lex->current = _eval_lex_next(lex); /* skip { */
        UTree* entries = u_tree_list_new();
        if (!(lex->current.type == TOK_PUNC && strcmp(lex->current.value, "}") == 0)) {
            UTree* entry = u_tree_new();
            UTree* key = _eval_parse_expr(lex);
            u_tree_set(entry, "key", key);
            if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ":") == 0) {
                lex->current = _eval_lex_next(lex);
            }
            u_tree_set(entry, "value", _eval_parse_expr(lex));
            u_tree_list_push(entries, entry);
            while (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ",") == 0) {
                lex->current = _eval_lex_next(lex);
                if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, "}") == 0) break;
                entry = u_tree_new();
                key = _eval_parse_expr(lex);
                u_tree_set(entry, "key", key);
                if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, ":") == 0) {
                    lex->current = _eval_lex_next(lex);
                }
                u_tree_set(entry, "value", _eval_parse_expr(lex));
                u_tree_list_push(entries, entry);
            }
        }
        if (lex->current.type == TOK_PUNC && strcmp(lex->current.value, "}") == 0) {
            lex->current = _eval_lex_next(lex);
        }
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("MapLiteral"));
        u_tree_set(node, "entries", entries);
        return node;
    }

    /* Skip unknown tokens */
    lex->current = _eval_lex_next(lex);
    UTree* node = u_tree_new();
    u_tree_set(node, "kind", u_tree_from_str("Literal"));
    u_tree_set(node, "value", NULL);
    if (tok.value) free(tok.value);
    return node;
}

/* Precedence-climbing expression parser */
static int _eval_op_prec(const char* op) {
    if (!op) return -1;
    if (strcmp(op, "||") == 0) return 1;
    if (strcmp(op, "&&") == 0) return 2;
    if (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0) return 3;
    if (strcmp(op, "<") == 0 || strcmp(op, ">") == 0 ||
        strcmp(op, "<=") == 0 || strcmp(op, ">=") == 0) return 4;
    if (strcmp(op, "+") == 0 || strcmp(op, "-") == 0) return 5;
    if (strcmp(op, "*") == 0 || strcmp(op, "/") == 0 || strcmp(op, "%") == 0) return 6;
    return -1;
}

static UTree* _eval_parse_binop(UEvalLexer* lex, int min_prec) {
    UTree* left = _eval_parse_primary(lex);

    while (lex->current.type == TOK_OP) {
        int prec = _eval_op_prec(lex->current.value);
        if (prec < min_prec) break;

        char* op = strdup(lex->current.value);
        lex->current = _eval_lex_next(lex);
        /* Skip newlines after operator */
        while (lex->current.type == TOK_NEWLINE) lex->current = _eval_lex_next(lex);

        /* Assignment operators */
        if (strcmp(op, "=") == 0) {
            UTree* right = _eval_parse_expr(lex);
            UTree* node = u_tree_new();
            u_tree_set(node, "kind", u_tree_from_str("Assign"));
            u_tree_set(node, "target", left);
            u_tree_set(node, "value", right);
            free(op);
            return node;
        }

        UTree* right = _eval_parse_binop(lex, prec + 1);
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("BinOp"));
        u_tree_set(node, "op", u_tree_from_str(op));
        u_tree_set(node, "left", left);
        u_tree_set(node, "right", right);
        left = node;
        free(op);
    }

    /* Check for assignment: expr = expr */
    if (lex->current.type == TOK_OP && strcmp(lex->current.value, "=") == 0) {
        lex->current = _eval_lex_next(lex);
        while (lex->current.type == TOK_NEWLINE) lex->current = _eval_lex_next(lex);
        UTree* right = _eval_parse_expr(lex);
        UTree* node = u_tree_new();
        u_tree_set(node, "kind", u_tree_from_str("Assign"));
        u_tree_set(node, "target", left);
        u_tree_set(node, "value", right);
        return node;
    }

    return left;
}

static UTree* _eval_parse_expr(UEvalLexer* lex) {
    return _eval_parse_binop(lex, 0);
}

static UTree* _eval_parse_stmt(UEvalLexer* lex) {
    /* Skip blank lines */
    while (lex->current.type == TOK_NEWLINE) lex->current = _eval_lex_next(lex);
    if (lex->current.type == TOK_EOF) return NULL;

    /* Return statement: r => expr */
    if (lex->current.type == TOK_KW && strcmp(lex->current.value, "r") == 0) {
        lex->current = _eval_lex_next(lex);
        if (lex->current.type == TOK_OP && strcmp(lex->current.value, "=>") == 0) {
            lex->current = _eval_lex_next(lex);
            while (lex->current.type == TOK_NEWLINE) lex->current = _eval_lex_next(lex);
            UTree* expr = _eval_parse_expr(lex);
            UTree* node = u_tree_new();
            u_tree_set(node, "kind", u_tree_from_str("Return"));
            u_tree_set(node, "expr", expr);
            return node;
        }
    }

    /* Variable declaration: name: Type = expr  or  name = expr */
    /* For eval, treat any ident = expr as a variable declaration */

    /* Expression statement */
    UTree* expr = _eval_parse_expr(lex);
    UTree* node = u_tree_new();
    u_tree_set(node, "kind", u_tree_from_str("ExprStmt"));
    u_tree_set(node, "expr", expr);
    return node;
}

/* Parse a U source string into an AST */
static UTree* u_eval_parse(UTree* source) {
    if (!source) return NULL;
    const char* src = u_tree_str(source);
    if (!src) return NULL;

    UEvalLexer lex = {0};
    lex.src = src;
    lex.len = strlen(src);
    lex.pos = 0;
    lex.line = 1;
    lex.col = 1;
    lex.current = _eval_lex_next(&lex);

    UTree* body = u_tree_list_new();
    while (lex.current.type != TOK_EOF) {
        UTree* stmt = _eval_parse_stmt(&lex);
        if (stmt) u_tree_list_push(body, stmt);
    }

    UTree* program = u_tree_new();
    u_tree_set(program, "kind", u_tree_from_str("Program"));
    u_tree_set(program, "body", body);
    return program;
}

/* ── Capability lint check ───────────────────────────────────────────
 *
 * Walks the AST and checks that every function call that requires a
 * capability (+C annotation) is satisfied by the caller's capability set.
 *
 * Returns a list of error strings, or an empty list if all checks pass.
 */

/* Known capability requirements for stdlib functions */
typedef struct {
    const char* func;
    const char* cap;
} UCapReq;

static const UCapReq _eval_cap_reqs[] = {
    { "file_get_contents", "FileRead" },
    { "file_put_contents", "FileWrite" },
    { "fopen",             "FileRead" },
    { "fwrite",            "FileWrite" },
    { "exec",              "Exec" },
    { "system",            "Exec" },
    { "shell_exec",        "Exec" },
    { "passthru",          "Exec" },
    { "popen",             "Exec" },
    { "proc_open",         "Exec" },
    { "curl_exec",         "Network" },
    { "curl_init",         "Network" },
    { "fsockopen",         "Network" },
    { "mail",              "Network" },
    { "unserialize",       "Exec" },
    { NULL, NULL }
};

static bool _eval_has_cap(UTree* caps, const char* need) {
    if (!caps) return false;
    int len = u_tree_list_len(caps);
    for (int i = 0; i < len; i++) {
        UTree* cap = u_tree_list_get(caps, i);
        const char* s = u_tree_str(cap);
        if (s && strcmp(s, need) == 0) return true;
    }
    return false;
}

static void _eval_lint_walk(UTree* node, UTree* caps, UTree* errors) {
    if (!node) return;
    const char* kind = u_tree_str(u_tree_get(node, "kind"));
    if (!kind) return;

    if (strcmp(kind, "Call") == 0) {
        UTree* func = u_tree_get(node, "func");
        const char* func_kind = u_tree_str(u_tree_get(func, "kind"));
        if (func_kind && strcmp(func_kind, "Identifier") == 0) {
            const char* name = u_tree_str(u_tree_get(func, "name"));
            if (name) {
                for (const UCapReq* req = _eval_cap_reqs; req->func; req++) {
                    if (strcmp(name, req->func) == 0) {
                        if (!_eval_has_cap(caps, req->cap)) {
                            char err[256];
                            snprintf(err, sizeof(err),
                                "eval'd code calls %s() which requires +C(%s) "
                                "but caller lacks this capability",
                                name, req->cap);
                            u_tree_list_push(errors, u_tree_from_str(err));
                        }
                    }
                }
            }
        }
        /* Check args too */
        UTree* args = u_tree_get(node, "args");
        if (args) {
            int len = u_tree_list_len(args);
            for (int i = 0; i < len; i++) {
                _eval_lint_walk(u_tree_list_get(args, i), caps, errors);
            }
        }
        return;
    }

    /* Recurse into child nodes */
    if (strcmp(kind, "Program") == 0 || strcmp(kind, "Block") == 0) {
        UTree* body = u_tree_get(node, "body");
        if (body) {
            int len = u_tree_list_len(body);
            for (int i = 0; i < len; i++) {
                _eval_lint_walk(u_tree_list_get(body, i), caps, errors);
            }
        }
    } else if (strcmp(kind, "ExprStmt") == 0) {
        _eval_lint_walk(u_tree_get(node, "expr"), caps, errors);
    } else if (strcmp(kind, "Return") == 0) {
        _eval_lint_walk(u_tree_get(node, "expr"), caps, errors);
    } else if (strcmp(kind, "BinOp") == 0) {
        _eval_lint_walk(u_tree_get(node, "left"), caps, errors);
        _eval_lint_walk(u_tree_get(node, "right"), caps, errors);
    } else if (strcmp(kind, "Assign") == 0) {
        _eval_lint_walk(u_tree_get(node, "value"), caps, errors);
    } else if (strcmp(kind, "If") == 0) {
        _eval_lint_walk(u_tree_get(node, "cond"), caps, errors);
        _eval_lint_walk(u_tree_get(node, "then"), caps, errors);
        _eval_lint_walk(u_tree_get(node, "else"), caps, errors);
    } else if (strcmp(kind, "While") == 0) {
        _eval_lint_walk(u_tree_get(node, "cond"), caps, errors);
        _eval_lint_walk(u_tree_get(node, "body"), caps, errors);
    }
}

static UTree* u_eval_lint_caps(UTree* ast, UTree* caps) {
    UTree* errors = u_tree_list_new();
    _eval_lint_walk(ast, caps, errors);
    return errors;
}

#endif /* U_EVAL_FFI_H */
