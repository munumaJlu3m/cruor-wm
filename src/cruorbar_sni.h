#ifndef CRUORBAR_SNI_H
#define CRUORBAR_SNI_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define CRUOR_SNI_MAX_ITEMS 16
#define CRUOR_SNI_ICON_SZ 16
#define CRUOR_SNI_ICON_PX 32

struct cruor_sni_item {
    char bus[128];
    char owner[128];
    char path[128];
    char menu_path[128];
    char icon_name[128];
    char icon_theme_path[256];
    char label[48];
    char tooltip[96];
    bool has_icon;
    bool was_attention;
    uint32_t icon_argb[CRUOR_SNI_ICON_PX * CRUOR_SNI_ICON_PX];
};

struct cruor_sni;

struct cruor_sni *cruor_sni_init(void);
void cruor_sni_destroy(struct cruor_sni *sni);
int cruor_sni_fd(struct cruor_sni *sni);
int cruor_sni_menu_fd(struct cruor_sni *sni);
void cruor_sni_menu_dispatch(struct cruor_sni *sni);
void cruor_sni_on_child(struct cruor_sni *sni, pid_t pid, int status);
void cruor_sni_tick(struct cruor_sni *sni);
bool cruor_sni_dispatch(struct cruor_sni *sni);
int cruor_sni_count(struct cruor_sni *sni);
unsigned cruor_sni_rev(struct cruor_sni *sni);
const struct cruor_sni_item *cruor_sni_get(struct cruor_sni *sni, int idx);
void cruor_sni_activate(struct cruor_sni *sni, int idx, int x, int y, bool menu);

#endif
