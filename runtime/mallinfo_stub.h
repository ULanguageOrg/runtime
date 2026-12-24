#ifndef _MALLINFO_STUB_H
#define _MALLINFO_STUB_H
struct mallinfo { int arena; int ordblks; int smblks; int hblks; int hblkhd; int usmblks; int fsmblks; int uordblks; int fordblks; int keepcost; };
static inline struct mallinfo mallinfo(void) { struct mallinfo m = {0}; return m; }
#endif
