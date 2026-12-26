/* m_card.h - saved games on the memory card in port 1 */
#ifndef __M_CARD__
#define __M_CARD__

/* results */
#define CARD_OK          0
#define CARD_NONE        1      /* no card in port 1 */
#define CARD_UNFORMATTED 2
#define CARD_ERROR       3      /* read/write failure */
#define CARD_FULL        4      /* not enough free blocks (card_needblocks) */
#define CARD_TOOBIG      5      /* the game state does not fit the work memory */
#define CARD_BADSAVE     6      /* damaged or foreign file */

#define CARD_SLOTS 6

/* the first 128 bytes after the title and icon */
typedef struct {
    char magic[4];              /* "D2SV" */
    long rawsize;               /* id's savegame buffer */
    long compsize;              /* LZSS data that follows the header */
    long checksum;              /* of the uncompressed buffer */
    unsigned char skill, episode, map, version;
    unsigned char players[4];
    char desc[24];
} cardinfo_t;

void M_CardInit(void);
int M_CardRefresh(void);                        /* check the card and read its directory */
int M_CardSlotName(int slot, char *name);       /* 1: the slot holds a saved game */
int M_CardFormat(void);

/* saving: archive into the returned buffer (at most *maxlen bytes), then M_CardSave */
unsigned char *M_CardSaveBuffer(int *maxlen);
int M_CardSave(int slot, const char *desc, int rawlen, int skill, int episode, int map,
               const int *players);

/* loading: the header first (to set up the level), then the data */
int M_CardLoadInfo(int slot, cardinfo_t *info);
unsigned char *M_CardLoadData(int slot, const cardinfo_t *info);

const char *M_CardMessage(int result);
extern int card_needblocks;

#endif
