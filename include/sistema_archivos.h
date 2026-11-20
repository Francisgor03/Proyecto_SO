#ifndef SISTEMA_ARCHIVOS_H
#define SISTEMA_ARCHIVOS_H

#include <stdint.h>

#define FS_MAGIC 0x43524653u
#define FS_VERSION 1u
#define FS_BLOCK_SIZE 256u
#define FS_BLOCK_COUNT 256u
#define FS_INODE_COUNT 64u
#define FS_BITMAP_BLOCK 5u
#define FS_INODE_TABLE_START 6u
#define FS_DATA_START 29u
#define FS_MAX_USERS 16u
#define FS_NAME_SIZE 27u
#define FS_MAX_DIRECT 8u
#define FS_MAX_LINE 1024u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint32_t block_count;
    uint32_t inode_count;
    uint32_t data_start;
    uint32_t root_inode;
    uint32_t next_uid;
    uint32_t reserved[56];
} fs_superblock_t;

typedef struct {
    uint32_t used;
    uint32_t uid;
    char name[24];
    char password[32];
} fs_user_t;

typedef struct {
    uint32_t used;
    uint32_t type;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t size;
    uint32_t blocks;
    uint64_t created;
    uint64_t modified;
    uint32_t direct[FS_MAX_DIRECT];
} fs_inode_t;

typedef struct {
    uint32_t inode;
    char name[FS_NAME_SIZE + 1];
} fs_dirent_t;

int fs_startup(const char *container_path);
void fs_shutdown(void);
int ejecutar_comando_fs(char *args[]);

#endif
