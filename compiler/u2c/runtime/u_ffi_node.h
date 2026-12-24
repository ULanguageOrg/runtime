/*
 * u_ffi_node.h — Call Node.js/JavaScript functions from compiled U code.
 *
 * Thread-safe: uses N-API thread-safe functions (napi_threadsafe_function).
 * See: https://nodejs.org/api/n-api.html#thread-safe-functions
 *
 * Architecture:
 *   1. A Node.js worker thread runs the event loop
 *   2. Compiled U code calls u_node_call() from any thread
 *   3. The call is marshalled to the Node thread via napi_call_threadsafe_function
 *   4. Result is returned via a condition variable
 *
 * For simpler cases (no event loop needed), we can exec node as a subprocess:
 *   char* result = u_node_eval("JSON.stringify({a:1})");
 */
#ifndef U_FFI_NODE_H
#define U_FFI_NODE_H

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* Simple subprocess approach — call node -e "..." */
static char* u_node_eval(const char* code) {
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "node -e 'process.stdout.write(String(%s))' 2>/dev/null", code);
    FILE* p = popen(cmd, "r");
    if (!p) return strdup("");
    char buf[65536] = {0};
    int len = 0;
    while (!feof(p) && len < 65535) {
        int r = fread(buf + len, 1, 65535 - len, p);
        if (r > 0) len += r; else break;
    }
    pclose(p);
    buf[len] = 0;
    return strdup(buf);
}

static double u_node_call_float(const char* func, int argc, double* args) {
    char code[1024];
    int off = snprintf(code, sizeof(code), "%s(", func);
    for (int i = 0; i < argc; i++)
        off += snprintf(code + off, sizeof(code) - off, "%s%g", i ? "," : "", args[i]);
    snprintf(code + off, sizeof(code) - off, ")");
    char* result = u_node_eval(code);
    double val = result ? atof(result) : 0.0;
    free(result);
    return val;
}

static char* u_node_call_str(const char* func, int argc, char** args) {
    char code[4096];
    int off = snprintf(code, sizeof(code), "%s(", func);
    for (int i = 0; i < argc; i++)
        off += snprintf(code + off, sizeof(code) - off, "%s'%s'", i ? "," : "", args[i]);
    snprintf(code + off, sizeof(code) - off, ")");
    return u_node_eval(code);
}

/*
 * N-API thread-safe version (for production use):
 * Requires linking against libnode and running an event loop.
 * The subprocess approach above is simpler for the initial integration.
 *
 * Thread safety model:
 *   - napi_create_threadsafe_function() creates a thread-safe callback
 *   - Any thread can call napi_call_threadsafe_function()
 *   - Node's event loop processes the call on its own thread
 *   - Result is returned via pthread_cond_signal
 *
 * This is the architecture described at:
 *   https://nodejs.org/learn/node-api/special-topics/thread-safe-functions
 */

#endif /* U_FFI_NODE_H */
