#ifndef __MGS_LIBFS_H__
#define __MGS_LIBFS_H__

#include <sys/types.h>
#include "cdbios.h"
#include "datacnf.h"

#define FS_SECTOR_SIZE     2048    // x1 CD-ROM sector
#define FS_CDLOAD_BUF_SIZE ( FS_SECTOR_SIZE * 48 )

typedef struct _FS_STAGE_INFO   // private to stageld.c
{
    int           mode;
    CDBIOS_TASK  *task;
    void         *buffer;
    DATACNF      *datacnf;
    void         *tags;
    DATACNF_TAG  *tag_start1;   // todo: rename this
    DATACNF_TAG  *tag_end1;     // todo: rename this
    DATACNF_TAG  *tag_start2;   // todo: rename this
    DATACNF_TAG  *tag_end2;     // todo: rename this
    int           size;
    int           field_28;
    DATACNF_TAG  *tag;
    void         *current_ptr;
    int           remaining;
} FS_STAGE_INFO;

typedef struct _FS_FILE_INFO
{
    const char *name;
    u_int       pos;
} FS_FILE_INFO;

typedef struct _FS_MOVIE_FILE
{
    unsigned short id;
    unsigned short frame;
    int            pos;
} FS_MOVIE_FILE;

typedef struct _FS_MEMFILE
{
    int id;
    int *ptr;
    int size;
} FS_MEMFILE;

typedef char * (*TFsCallback)(char *);
typedef void (*TFsSoundCallback)(void);

/* select.c */
void FS_StartDaemon(void);
void FS_CdStageProgBinFix(void);

/* fscd.c */
extern FS_FILE_INFO fs_file_info[]; /* in file.cnf */

// NOTE: fs_file_info actually has FS_MAX_FILEID+1 elements,
// but the last is a dummy entry to denote the end of the table.

#define FS_FILEID_STAGE         (0)     // STAGE.DIR
#define FS_FILEID_RADIO         (1)     // RADIO.DAT
#define FS_FILEID_FACE          (2)     // FACE.DAT
#define FS_FILEID_ZMOVIE        (3)     // ZMOVIE.STR
#define FS_FILEID_VOX           (4)     // VOX.DAT
#define FS_FILEID_DEMO          (5)     // DEMO.DAT
#define FS_FILEID_BRF           (6)     // BRF.DAT
#define FS_MAX_FILEID           (7)

int  FS_ResetCdFilePosition(void *buffer);
void FS_CDInit(void);
void FS_LoadFileRequest(int fileno, int offset, int size, void *buffer);
int  FS_LoadFileSync(void);
void MakeFullPath(char *name, char *buffer);

/* srchfile.c */
int  FS_CdMakePositionTable(char *buffer, FS_FILE_INFO *finfo);

/* cdstage.c */
void FS_CdStageFileInit(void *buffer, int sector);
int  FS_CdGetStageFileTop(char *filename);

/* stageld.c */
void *FS_LoadStageRequest(const char *dirname);
int  FS_LoadStageSync(void *info);
void FS_LoadStageComplete(void *info);

/* movie.c */
void FS_MovieFileInit(void *buffer, int sector);
FS_MOVIE_FILE *FS_GetMovieInfo( unsigned int to_find );

/* memfile.c */
void FS_EnableMemfile( int read, int write );
void FS_ClearMemfile( void );
int FS_WriteMemfile( int id, int **buf_ptr, int size );
int FS_ReadMemfile( int id, int **buf_ptr );

/* stream.c */
void FS_StreamTaskStart(int sector);
int  FS_StreamTaskState(void);
void FS_StreamTaskInit(void);
int  FS_StreamSync(void);
void FS_StreamCD(void);
int  FS_StreamGetTop(int is_demo);
int  FS_StreamInit(void *pHeap, int heapSize);
void FS_StreamStop(void);
void FS_StreamOpen(void);
void FS_StreamClose(void);
int  FS_StreamIsEnd(void);
void *FS_StreamGetData(int target_type);
int  FS_StreamGetSize(void *stream);
void FS_StreamUngetData(void *stream);
void FS_StreamClear(void *stream);
void FS_StreamClearType( void *stream, int target_type );
int  FS_StreamGetEndFlag(void);
int  FS_StreamIsForceStop(void);
void FS_StreamTickStart(void);
void FS_StreamSoundMode(void);
int  FS_StreamGetTick(void);

#ifdef __psyz
/* The disc tray (port/virtual_cd.c). There is no drive: each disc is a
 * directory of its files, and "inserting" one reopens the virtual CD on it.
 * disc: 0 = disc 1, 1 = disc 2. Returns 0, or -1 when that disc's files are
 * not there (the tray keeps the disc it had). */
int  Mgs_CdInsertDisc(int disc);
int  Mgs_CdCurrentDisc(void);

/* The disc-change actors (change, ab_ch, demosel, title) poll the drive
 * through a fixed sequence of steps: 0-3 stop it and wait for the lid to open
 * and close, 4 waits for START, 5-7 spin it up and read the TOC, 8 reads the
 * volume descriptor and identifies the disc (FS_ResetCdFilePosition), 9 / 10
 * are the verdict. With a tray and no drive, steps 0-3 put the wanted disc in
 * and 5-7 have nothing to do; the START prompt and the identification run as
 * on the console. */
#define MGS_TRAY_STEP(step, disc)        \
    do {                                 \
        if ((step) <= 3) {               \
            Mgs_CdInsertDisc(disc);      \
            (step) = 4;                  \
            return;                      \
        }                                \
        if ((step) >= 5 && (step) <= 7)  \
            (step) = 8;                  \
    } while (0)
#endif

#endif // __MGS_LIBFS_H__
