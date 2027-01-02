#ifndef DRIVERS_NET_MT7921E_RSN_H
#define DRIVERS_NET_MT7921E_RSN_H

#include <types.h>

/*
 * What an access point offers in its RSN element, and what this station takes
 * from it: WPA2-Personal, WPA2-Personal with SHA-256, or WPA3-Personal (SAE),
 * always with CCMP-128, with or without protected management frames (PMF).
 */
enum {      /* AKM suite types of 00-0F-AC */
    MT7921E_AKM_PSK = 2,
    MT7921E_AKM_PSK_SHA256 = 6,
    MT7921E_AKM_SAE = 8,
};

enum { MT7921E_PMF_NONE, MT7921E_PMF_CAPABLE, MT7921E_PMF_REQUIRED };

/* An RSN element can have 255 bytes; real ones have 20 to 40. */
#define MT7921E_RSNE_MAX  72U
#define MT7921E_RSNXE_MAX 8U

typedef struct {
    uint8_t usable;             /* CCMP and an AKM from above */
    uint8_t psk, psk_sha256, sae;
    uint8_t pmf;                /* MT7921E_PMF_* */
    uint8_t h2e;                /* SAE "hash to element" (RSNXE) */
    uint8_t rsne_length;        /* with id and length; message 3 repeats it */
    uint8_t rsne[MT7921E_RSNE_MAX];
    uint8_t rsnxe_length;
    uint8_t rsnxe[MT7921E_RSNXE_MAX];
} mt7921e_rsn_info_t;

/* The choice for one association. */
typedef struct {
    uint8_t akm;
    uint8_t pmf;                /* management frames are protected */
    uint8_t h2e;
    /* Our RSNE, then our RSNXE if there is one: the same bytes go into the
     * association request and into message 2, where the AP compares them. */
    uint8_t rsne_length, ie_length;
    uint8_t ie[29];
} mt7921e_rsn_t;

/* Plain WPA2-Personal without PMF. */
extern const mt7921e_rsn_t mt7921e_rsn_wpa2;

/* An element from a beacon (id 48 or 244, body without id and length). */
void mt7921e_rsn_parse(mt7921e_rsn_info_t *info, uint8_t id, const uint8_t *body, size_t length);
/* The best common choice; wpa3 = 0 leaves SAE out. -1: nothing in common. */
int mt7921e_rsn_choose(mt7921e_rsn_t *rsn, const mt7921e_rsn_info_t *info, int wpa3);

/* Group management frames of an AP with PMF end with a MIC made with the IGTK. */
typedef struct {
    uint8_t valid[2];           /* key ids 4 and 5 */
    uint8_t key[2][16];
    uint64_t ipn[2];            /* the last accepted packet number */
} mt7921e_igtk_t;

/* 0: authentic and new. The frame is a whole management MPDU. */
int mt7921e_rsn_check_group_mgmt(mt7921e_igtk_t *igtk, const uint8_t *frame, size_t length);
/* Deauthentication, disassociation and most action frames need protection. */
int mt7921e_rsn_is_robust(const uint8_t *frame, size_t length);

#endif
