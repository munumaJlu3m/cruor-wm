#ifndef CRUORBAR_SNI_H
#define CRUORBAR_SNI_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define CRUOR_SNI_MAX_ITEMS 16
#define CRUOR_SNI_ICON_SZ 16

struct cruor_sni_item {
    char bus[128];
    char owner[64];
    char path[128];
    char menu_path[128];
    char icon_name[128];
    char label[48];
    bool has_icon;
    uint32_t icon_argb[CRUOR_SNI_ICON_SZ * CRUOR_SNI_ICON_SZ];
};

struct cruor_sni;

struct cruor_sni *cruor_sni_init(void);
void cruor_sni_destroy(struct cruor_sni *sni);
int cruor_sni_fd(struct cruor_sni *sni);
int cruor_sni_menu_fd(struct cruor_sni *sni);
void cruor_sni_menu_dispatch(struct cruor_sni *sni);
void cruor_sni_on_child(struct cruor_sni *sni, pid_t pid, int status);
bool cruor_sni_dispatch(struct cruor_sni *sni);
int cruor_sni_count(struct cruor_sni *sni);
unsigned cruor_sni_rev(struct cruor_sni *sni);
const struct cruor_sni_item *cruor_sni_get(struct cruor_sni *sni, int idx);
void cruor_sni_activate(struct cruor_sni *sni, int idx, int x, int y, bool menu);

#endif
