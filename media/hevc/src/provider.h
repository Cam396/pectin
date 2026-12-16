// VideoToolbox side: one decoder class for hvc1 and hev1, registered when
// VideoToolbox appears in the process. Never loads VideoToolbox itself.
#ifndef MH_PROVIDER_H
#define MH_PROVIDER_H
void mhp_install(void);
extern void (*mhp_note)(const char *what, int value);   // optional log
#endif
