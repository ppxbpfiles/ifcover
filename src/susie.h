#ifndef IFCOVER_SUSIE_H
#define IFCOVER_SUSIE_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>

/* Susie 00IN error codes */
#define SPI_NO_FUNCTION      (-1)
#define SPI_ALL_RIGHT        0
#define SPI_ABORT            1
#define SPI_NOT_SUPPORT      2
#define SPI_OUT_OF_ORDER     3
#define SPI_NO_MEMORY        4
#define SPI_MEMORY_ERROR     5
#define SPI_FILE_READ_ERROR  6
#define SPI_WINDOW_ERROR     7
#define SPI_OTHER_ERROR      8
#define SPI_FILE_WRITE_ERROR 9
#define SPI_END_OF_FILE      10

/* Input flags (flag & 7) */
#define SPI_INPUT_DISK       0
#define SPI_INPUT_MEMORY     1

#pragma pack(push, 1)
typedef struct PictureInfo {
    long   left;
    long   top;
    long   width;
    long   height;
    WORD   x_density;
    WORD   y_density;
    short  colorDepth;
#ifdef _WIN64
    char   dummy[2];
#endif
    HLOCAL hInfo;
} PictureInfo;
#pragma pack(pop)

typedef int (CALLBACK *SUSIE_PROGRESS)(int nNum, int nDenom, LONG_PTR lData);

/* Common input descriptor passed to internal handlers */
typedef struct IfCoverInput {
    int            is_memory;
    const wchar_t *path;       /* Valid when !is_memory */
    LONG_PTR       offset;     /* Start offset when !is_memory */
    const uint8_t *mem;        /* Valid when is_memory */
    size_t         mem_size;   /* Valid when is_memory */
} IfCoverInput;

#endif /* IFCOVER_SUSIE_H */
