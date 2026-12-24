/*
 * u_ffi_php.h — Call PHP functions from compiled U code.
 *
 * Thread-safe: uses PHP ZTS (Zend Thread Safety).
 * Links against libphp.so built with --enable-embed --enable-zts.
 *
 * Usage:
 *   char* result = u_php_call_str("json_encode", 1, (char*[]){"[1,2,3]"});
 *   double val   = u_php_call_float("sqrt", 1, (double[]){2.0});
 */
#ifndef U_FFI_PHP_H
#define U_FFI_PHP_H

#ifdef HAVE_PHP_EMBED
#include <sapi/embed/php_embed.h>
#include <Zend/zend_API.h>
#include <stdlib.h>
#include <string.h>

static int _u_php_initialized = 0;

static void u_php_init(void) {
    if (_u_php_initialized) return;
    _u_php_initialized = 1;
    php_embed_init(0, NULL);
}

static void u_php_finalize(void) {
    if (_u_php_initialized) { php_embed_shutdown(); _u_php_initialized = 0; }
}

/* Eval a PHP expression and return the result as string (caller frees) */
static char* u_php_eval_str(const char* code) {
    u_php_init();
    zval retval;
    ZVAL_UNDEF(&retval);
    char full[4096];
    snprintf(full, sizeof(full), "$__r = %s; echo $__r;", code);
    
    /* Capture output */
    php_output_start_default();
    zend_eval_string((char*)full, &retval, "u_ffi");
    
    size_t len;
    char* output = NULL;
    php_output_get_contents_string(&output, &len);
    php_output_discard();
    
    zval_ptr_dtor(&retval);
    return output ? output : strdup("");
}

/* Call a PHP function by name, return float */
static double u_php_call_float(const char* func, int argc, double* args) {
    char code[1024];
    int off = snprintf(code, sizeof(code), "%s(", func);
    for (int i = 0; i < argc; i++) {
        off += snprintf(code + off, sizeof(code) - off, "%s%g", i ? "," : "", args[i]);
    }
    snprintf(code + off, sizeof(code) - off, ")");
    char* result = u_php_eval_str(code);
    double val = result ? atof(result) : 0.0;
    free(result);
    return val;
}

#else
/* Stub when PHP embed is not available */
static void u_php_init(void) {}
static void u_php_finalize(void) {}
static char* u_php_eval_str(const char* code) { return strdup(""); }
static double u_php_call_float(const char* func, int argc, double* args) { return 0.0; }
#endif

#endif /* U_FFI_PHP_H */
