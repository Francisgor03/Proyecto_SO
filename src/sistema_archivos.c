#define _POSIX_C_SOURCE 200809L
#include "sistema_archivos.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FS_TYPE_FILE 1u
#define FS_TYPE_DIR 2u
#define FS_MODE_DEFAULT_FILE 0644u
#define FS_MODE_DEFAULT_DIR 0755u
#define FS_UID_ADMIN 0u
#define FS_UID_GUEST UINT32_MAX
#define FS_BITMAP_BYTES ((FS_BLOCK_COUNT + 7u) / 8u)
#define FS_DIR_ENTRIES (FS_MAX_DIRECT * (FS_BLOCK_SIZE / sizeof(fs_dirent_t)))
#define FS_USERS_OFFSET ((off_t)sizeof(fs_superblock_t))
#define FS_BITMAP_OFFSET ((off_t)FS_BITMAP_BLOCK * FS_BLOCK_SIZE)
#define FS_INODE_OFFSET ((off_t)FS_INODE_TABLE_START * FS_BLOCK_SIZE)

_Static_assert(sizeof(fs_superblock_t) == FS_BLOCK_SIZE, "superbloque de un bloque");
_Static_assert(sizeof(fs_dirent_t) == 32u, "entrada de directorio de 32 bytes");
_Static_assert(sizeof(fs_inode_t) == 80u, "i-nodo de 80 bytes");

typedef struct {
    int fd;
    int mounted;
    uint32_t cwd;
    uint32_t uid;
    fs_superblock_t sb;
    unsigned char bitmap[FS_BITMAP_BYTES];
    fs_user_t users[FS_MAX_USERS];
} fs_state_t;

static fs_state_t g_fs = {.fd = -1};

static off_t block_offset(uint32_t block) {
    return (off_t)block * FS_BLOCK_SIZE;
}

static int io_full(int fd, void *buffer, size_t size, off_t offset, int write_mode) {
    size_t done = 0;
    while (done < size) {
        ssize_t result = write_mode
            ? pwrite(fd, (const char *)buffer + done, size - done, offset + (off_t)done)
            : pread(fd, (char *)buffer + done, size - done, offset + (off_t)done);
        if (result == -1 && errno == EINTR) continue;
        if (result <= 0) {
            return -1;
        }
        done += (size_t)result;
    }
    return 0;
}

static int write_metadata(void) {
    if (io_full(g_fs.fd, &g_fs.sb, sizeof(g_fs.sb), 0, 1) == -1 ||
        io_full(g_fs.fd, g_fs.users, sizeof(g_fs.users), FS_USERS_OFFSET, 1) == -1 ||
        io_full(g_fs.fd, g_fs.bitmap, sizeof(g_fs.bitmap), FS_BITMAP_OFFSET, 1) == -1) {
        perror("filesystem metadata");
        return -1;
    }
    if (fsync(g_fs.fd) == -1) {
        perror("filesystem fsync");
        return -1;
    }
    return 0;
}

static int read_inode(uint32_t number, fs_inode_t *inode) {
    if (number >= FS_INODE_COUNT || io_full(g_fs.fd, inode, sizeof(*inode),
        FS_INODE_OFFSET + (off_t)number * sizeof(*inode), 0) == -1) {
        return -1;
    }
    if (inode->used && (inode->blocks > FS_MAX_DIRECT ||
        inode->size > inode->blocks * FS_BLOCK_SIZE)) {
        return -1;
    }
    for (uint32_t i = 0; inode->used && i < inode->blocks; i++) {
        if (inode->direct[i] < FS_DATA_START || inode->direct[i] >= FS_BLOCK_COUNT) {
            return -1;
        }
    }
    return 0;
}

static int write_inode(uint32_t number, const fs_inode_t *inode) {
    if (number >= FS_INODE_COUNT || io_full(g_fs.fd, (void *)inode, sizeof(*inode),
        FS_INODE_OFFSET + (off_t)number * sizeof(*inode), 1) == -1) {
        perror("inode");
        return -1;
    }
    return 0;
}

static int bit_get(uint32_t block) {
    return (g_fs.bitmap[block / 8u] >> (block % 8u)) & 1u;
}

static void bit_set(uint32_t block, int value) {
    if (value) {
        g_fs.bitmap[block / 8u] |= (unsigned char)(1u << (block % 8u));
    } else {
        g_fs.bitmap[block / 8u] &= (unsigned char)~(1u << (block % 8u));
    }
}

static int allocate_block(void) {
    for (uint32_t block = FS_DATA_START; block < FS_BLOCK_COUNT; block++) {
        if (!bit_get(block)) {
            unsigned char zero[FS_BLOCK_SIZE] = {0};
            if (io_full(g_fs.fd, zero, sizeof(zero), block_offset(block), 1) == -1) {
                perror("filesystem bloque");
                return -1;
            }
            bit_set(block, 1);
            return (int)block;
        }
    }
    fprintf(stderr, "Filesystem: no hay bloques libres\n");
    return -1;
}

static void release_block(uint32_t block) {
    if (block >= FS_DATA_START && block < FS_BLOCK_COUNT) {
        bit_set(block, 0);
    }
}

static int find_free_inode(void) {
    fs_inode_t inode;
    for (uint32_t i = 0; i < FS_INODE_COUNT; i++) {
        if (read_inode(i, &inode) == -1) {
            return -1;
        }
        if (!inode.used) return (int)i;
    }
    fprintf(stderr, "Filesystem: no hay inodos libres\n");
    return -1;
}

static int check_mode(const fs_inode_t *inode, int operation) {
    unsigned int shift;
    if (g_fs.uid == FS_UID_ADMIN) {
        return 1;
    }
    if (g_fs.uid == inode->uid) {
        shift = 6;
    } else {
        shift = 0;
    }
    return ((inode->mode >> shift) & (unsigned int)operation) == (unsigned int)operation;
}

static int dir_read(uint32_t dir_number, fs_dirent_t *entries, size_t count) {
    fs_inode_t dir;
    if (read_inode(dir_number, &dir) == -1 || !dir.used || dir.type != FS_TYPE_DIR) {
        return -1;
    }
    memset(entries, 0, count * sizeof(*entries));
    size_t capacity = count;
    size_t copied = 0;
    for (uint32_t i = 0; i < dir.blocks && copied < capacity; i++) {
        fs_dirent_t block_entries[FS_BLOCK_SIZE / sizeof(fs_dirent_t)];
        if (io_full(g_fs.fd, block_entries, sizeof(block_entries),
            block_offset(dir.direct[i]), 0) == -1) {
            return -1;
        }
        size_t block_count = sizeof(block_entries) / sizeof(block_entries[0]);
        if (block_count > capacity - copied) {
            block_count = capacity - copied;
        }
        memcpy(entries + copied, block_entries, block_count * sizeof(*entries));
        copied += block_count;
    }
    return 0;
}

static int dir_write(uint32_t dir_number, const fs_dirent_t *entries, size_t count) {
    fs_inode_t dir;
    if (read_inode(dir_number, &dir) == -1) {
        return -1;
    }
    size_t per_block = FS_BLOCK_SIZE / sizeof(fs_dirent_t);
    size_t needed = (count + per_block - 1u) / per_block;
    if (needed > FS_MAX_DIRECT) {
        fprintf(stderr, "Filesystem: directorio demasiado grande\n");
        return -1;
    }
    unsigned char previous_bitmap[FS_BITMAP_BYTES];
    memcpy(previous_bitmap, g_fs.bitmap, sizeof(previous_bitmap));
    while (dir.blocks < needed) {
        int block = allocate_block();
        if (block == -1) goto restore_bitmap;
        dir.direct[dir.blocks++] = (uint32_t)block;
    }
    while (dir.blocks > needed) {
        release_block(dir.direct[--dir.blocks]);
        dir.direct[dir.blocks] = 0;
    }
    for (size_t i = 0; i < needed; i++) {
        unsigned char buffer[FS_BLOCK_SIZE] = {0};
        size_t offset = i * per_block;
        size_t amount = count - offset;
        if (amount > per_block) {
            amount = per_block;
        }
        memcpy(buffer, entries + offset, amount * sizeof(*entries));
        if (io_full(g_fs.fd, buffer, sizeof(buffer), block_offset(dir.direct[i]), 1) == -1) {
            perror("filesystem directorio");
            goto restore_bitmap;
        }
    }
    dir.size = (uint32_t)(count * sizeof(*entries));
    dir.modified = (uint64_t)time(NULL);
    if (write_inode(dir_number, &dir) == -1) goto restore_bitmap;
    return 0;

restore_bitmap:
    memcpy(g_fs.bitmap, previous_bitmap, sizeof(previous_bitmap));
    return -1;
}

static int dir_find(uint32_t dir_number, const char *name, fs_dirent_t *found, size_t *index) {
    fs_inode_t dir;
    fs_dirent_t entries[FS_DIR_ENTRIES];
    if (read_inode(dir_number, &dir) == -1 || dir.type != FS_TYPE_DIR ||
        dir_read(dir_number, entries, sizeof(entries) / sizeof(entries[0])) == -1) {
        return -1;
    }
    size_t count = dir.size / sizeof(fs_dirent_t);
    for (size_t i = 0; i < count; i++) {
        if (strncmp(entries[i].name, name, sizeof(entries[i].name)) == 0) {
            if (found) {
                *found = entries[i];
            }
            if (index) {
                *index = i;
            }
            return 0;
        }
    }
    return -1;
}

static int split_parent(const char *path, char *parent, size_t parent_size,
                        char *name, size_t name_size) {
    char copy[FS_MAX_LINE];
    char *slash;
    if (!path || path[0] == '\0' || strlen(path) >= sizeof(copy)) {
        return -1;
    }
    snprintf(copy, sizeof(copy), "%s", path);
    slash = strrchr(copy, '/');
    if (!slash) {
        snprintf(parent, parent_size, ".");
    } else {
        *slash = '\0';
        snprintf(parent, parent_size, "%s", copy[0] ? copy : "/");
    }
    const char *basename = slash ? slash + 1 : copy;
    size_t length = strlen(basename);
    if (length == 0 || length >= name_size ||
        strcmp(basename, ".") == 0 || strcmp(basename, "..") == 0) {
        return -1;
    }
    memcpy(name, basename, length + 1);
    return 0;
}

/* Las primeras imagenes del formato v1 pueden carecer de la entrada "..". */
static int find_parent(uint32_t child, uint32_t *parent) {
    fs_dirent_t entry;
    if (dir_find(child, "..", &entry, NULL) == 0) {
        *parent = entry.inode;
        return 0;
    }
    for (uint32_t i = 0; i < FS_INODE_COUNT; i++) {
        fs_inode_t dir;
        fs_dirent_t entries[FS_DIR_ENTRIES];
        if (i == child || read_inode(i, &dir) == -1 || !dir.used ||
            dir.type != FS_TYPE_DIR || dir_read(i, entries, FS_DIR_ENTRIES) == -1) continue;
        for (size_t j = 0; j < dir.size / sizeof(entries[0]); j++) {
            if (entries[j].inode == child &&
                strncmp(entries[j].name, "..", sizeof(entries[j].name)) != 0) {
                *parent = i;
                return 0;
            }
        }
    }
    return -1;
}

static int resolve_path(const char *path, uint32_t *result) {
    char copy[FS_MAX_LINE];
    char *save = NULL;
    char *part;
    if (!path || !path[0] || strlen(path) >= sizeof(copy)) {
        return -1;
    }
    uint32_t current = path[0] == '/' ? g_fs.sb.root_inode : g_fs.cwd;
    snprintf(copy, sizeof(copy), "%s", path);
    part = strtok_r(copy, "/", &save);
    while (part) {
        fs_dirent_t entry;
        fs_inode_t dir;
        if (read_inode(current, &dir) == -1 || !dir.used || dir.type != FS_TYPE_DIR ||
            !check_mode(&dir, 1)) {
            return -1;
        }
        if (strcmp(part, "..") == 0) {
            if (current != g_fs.sb.root_inode && find_parent(current, &current) == -1) return -1;
        } else if (strcmp(part, ".") != 0) {
            if (dir_find(current, part, &entry, NULL) == -1) return -1;
            current = entry.inode;
        }
        part = strtok_r(NULL, "/", &save);
    }
    *result = current;
    return 0;
}

static int create_node(const char *path, uint32_t type, uint32_t mode) {
    char parent_path[FS_MAX_LINE], name[FS_NAME_SIZE + 1];
    uint32_t parent_number;
    fs_inode_t parent, inode;
    fs_dirent_t entries[FS_DIR_ENTRIES];
    size_t count;
    int number;
    if (split_parent(path, parent_path, sizeof(parent_path), name, sizeof(name)) == -1 ||
        resolve_path(parent_path, &parent_number) == -1 ||
        read_inode(parent_number, &parent) == -1 || parent.type != FS_TYPE_DIR ||
        !check_mode(&parent, 3) ||
        dir_find(parent_number, name, NULL, NULL) == 0) {
        fprintf(stderr, "Filesystem: no se puede crear '%s'\n", path);
        return -1;
    }
    if (dir_read(parent_number, entries, sizeof(entries) / sizeof(entries[0])) == -1) {
        return -1;
    }
    count = parent.size / sizeof(fs_dirent_t);
    if (count >= sizeof(entries) / sizeof(entries[0])) {
        fprintf(stderr, "Filesystem: directorio lleno\n");
        return -1;
    }
    number = find_free_inode();
    if (number == -1) {
        return -1;
    }
    inode = (fs_inode_t){
        .used = 1, .type = type, .mode = mode, .uid = g_fs.uid, .gid = g_fs.uid,
        .created = (uint64_t)time(NULL)
    };
    inode.modified = inode.created;
    unsigned char previous_bitmap[FS_BITMAP_BYTES];
    memcpy(previous_bitmap, g_fs.bitmap, sizeof(previous_bitmap));
    if (write_inode((uint32_t)number, &inode) == -1) return -1;
    if (type == FS_TYPE_DIR) {
        fs_dirent_t initial[2] = {{(uint32_t)number, "."}, {parent_number, ".."}};
        if (dir_write((uint32_t)number, initial, 2) == -1) goto discard_inode;
    }
    entries[count].inode = (uint32_t)number;
    snprintf(entries[count].name, sizeof(entries[count].name), "%s", name);
    if (dir_write(parent_number, entries, count + 1) == -1) goto discard_inode;
    return write_metadata();

discard_inode:
    memset(&inode, 0, sizeof(inode));
    if (write_inode((uint32_t)number, &inode) == 0) {
        memcpy(g_fs.bitmap, previous_bitmap, sizeof(previous_bitmap));
    }
    return -1;
}

static int current_user(const char *name) {
    for (size_t i = 0; i < FS_MAX_USERS; i++) {
        if (g_fs.users[i].used && strncmp(g_fs.users[i].name, name,
            sizeof(g_fs.users[i].name)) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int remove_node(const char *path) {
    char parent_path[FS_MAX_LINE], name[FS_NAME_SIZE + 1];
    uint32_t parent_number, number;
    fs_inode_t inode, parent;
    fs_dirent_t entries[FS_DIR_ENTRIES];
    size_t index, count;
    if (split_parent(path, parent_path, sizeof(parent_path), name, sizeof(name)) == -1 ||
        resolve_path(parent_path, &parent_number) == -1 ||
        dir_find(parent_number, name, NULL, &index) == -1 ||
        dir_read(parent_number, entries, sizeof(entries) / sizeof(entries[0])) == -1 ||
        read_inode(parent_number, &parent) == -1 ||
        !check_mode(&parent, 3)) {
        fprintf(stderr, "Filesystem: no se puede eliminar '%s'\n", path);
        return -1;
    }
    number = entries[index].inode;
    if (read_inode(number, &inode) == -1 || !inode.used) {
        fprintf(stderr, "Filesystem: acceso denegado\n");
        return -1;
    }
    if (inode.type == FS_TYPE_DIR) {
        if (number == g_fs.cwd) {
            fprintf(stderr, "Filesystem: no se puede eliminar el directorio actual\n");
            return -1;
        }
        count = inode.size / sizeof(fs_dirent_t);
        fs_dirent_t children[FS_DIR_ENTRIES];
        if (dir_read(number, children, FS_DIR_ENTRIES) == -1) return -1;
        for (size_t i = 0; i < count; i++) {
            if (strncmp(children[i].name, ".", sizeof(children[i].name)) != 0 &&
                strncmp(children[i].name, "..", sizeof(children[i].name)) != 0) {
                fprintf(stderr, "Filesystem: directorio no vacio\n");
                return -1;
            }
        }
    }
    count = parent.size / sizeof(fs_dirent_t);
    memmove(&entries[index], &entries[index + 1], (count - index - 1u) * sizeof(*entries));
    memset(&entries[count - 1u], 0, sizeof(*entries));
    fs_inode_t empty = {0};
    if (dir_write(parent_number, entries, count - 1u) == -1 ||
        write_inode(number, &empty) == -1) {
        return -1;
    }
    for (uint32_t i = 0; i < inode.blocks; i++) release_block(inode.direct[i]);
    return write_metadata();
}

static int write_file(const char *path, const char *text) {
    uint32_t number;
    fs_inode_t inode;
    size_t length = strlen(text), needed = (length + FS_BLOCK_SIZE - 1u) / FS_BLOCK_SIZE;
    if (resolve_path(path, &number) == -1 || read_inode(number, &inode) == -1 ||
        inode.type != FS_TYPE_FILE || !check_mode(&inode, 2) || needed > FS_MAX_DIRECT) {
        fprintf(stderr, "Filesystem: no se puede escribir '%s'\n", path);
        return -1;
    }
    unsigned char previous_bitmap[FS_BITMAP_BYTES];
    memcpy(previous_bitmap, g_fs.bitmap, sizeof(previous_bitmap));
    while (inode.blocks < needed) {
        int block = allocate_block();
        if (block == -1) goto restore_bitmap;
        inode.direct[inode.blocks++] = (uint32_t)block;
    }
    while (inode.blocks > needed) {
        release_block(inode.direct[--inode.blocks]);
        inode.direct[inode.blocks] = 0;
    }
    for (size_t i = 0; i < needed; i++) {
        size_t offset = i * FS_BLOCK_SIZE;
        size_t amount = length - offset;
        if (amount > FS_BLOCK_SIZE) amount = FS_BLOCK_SIZE;
        unsigned char block[FS_BLOCK_SIZE] = {0};
        memcpy(block, text + offset, amount);
        if (io_full(g_fs.fd, block, sizeof(block), block_offset(inode.direct[i]), 1) == -1) {
            perror("filesystem escritura");
            goto restore_bitmap;
        }
    }
    inode.size = (uint32_t)length;
    inode.modified = (uint64_t)time(NULL);
    if (write_inode(number, &inode) == -1) goto restore_bitmap;
    return write_metadata();

restore_bitmap:
    memcpy(g_fs.bitmap, previous_bitmap, sizeof(previous_bitmap));
    return -1;
}

static int read_file(const char *path) {
    uint32_t number;
    fs_inode_t inode;
    if (resolve_path(path, &number) == -1 || read_inode(number, &inode) == -1 ||
        inode.type != FS_TYPE_FILE || !check_mode(&inode, 4)) {
        fprintf(stderr, "Filesystem: no se puede leer '%s'\n", path);
        return -1;
    }
    size_t remaining = inode.size;
    for (uint32_t i = 0; i < inode.blocks && remaining; i++) {
        unsigned char block[FS_BLOCK_SIZE];
        size_t amount = remaining > FS_BLOCK_SIZE ? FS_BLOCK_SIZE : remaining;
        if (io_full(g_fs.fd, block, sizeof(block), block_offset(inode.direct[i]), 0) == -1) {
            return -1;
        }
        if (write(STDOUT_FILENO, block, amount) != (ssize_t)amount) {
            return -1;
        }
        remaining -= amount;
    }
    write(STDOUT_FILENO, "\n", 1);
    return 0;
}

static void print_stat(const char *path) {
    uint32_t number;
    fs_inode_t inode;
    if (resolve_path(path, &number) == -1 || read_inode(number, &inode) == -1) {
        fprintf(stderr, "Filesystem: ruta no encontrada\n");
        return;
    }
    printf("inode=%u tipo=%s tamano=%u bloques=%u propietario=%u modo=%04o\n",
        number, inode.type == FS_TYPE_DIR ? "directorio" : "archivo", inode.size,
        inode.blocks, inode.uid, inode.mode);
}

static int list_dir(const char *path) {
    uint32_t number;
    fs_inode_t dir;
    fs_dirent_t entries[FS_DIR_ENTRIES];
    if (resolve_path(path ? path : ".", &number) == -1 || read_inode(number, &dir) == -1 ||
        dir.type != FS_TYPE_DIR || !check_mode(&dir, 5) ||
        dir_read(number, entries, sizeof(entries) / sizeof(entries[0])) == -1) {
        fprintf(stderr, "Filesystem: no se puede listar\n");
        return -1;
    }
    size_t count = dir.size / sizeof(fs_dirent_t);
    for (size_t i = 0; i < count; i++) {
        fs_inode_t entry;
        if (strncmp(entries[i].name, ".", sizeof(entries[i].name)) == 0 ||
            strncmp(entries[i].name, "..", sizeof(entries[i].name)) == 0) continue;
        if (read_inode(entries[i].inode, &entry) == 0 && entry.used) {
            printf("%.*s%s\n", (int)sizeof(entries[i].name), entries[i].name,
                entry.type == FS_TYPE_DIR ? "/" : "");
        }
    }
    return 0;
}

static int initialize_disk(int fd) {
    unsigned char zero[FS_BLOCK_SIZE] = {0};
    if (ftruncate(fd, (off_t)FS_BLOCK_SIZE * FS_BLOCK_COUNT) == -1) {
        return -1;
    }
    memset(&g_fs.sb, 0, sizeof(g_fs.sb));
    g_fs.sb.magic = FS_MAGIC;
    g_fs.sb.version = FS_VERSION;
    g_fs.sb.block_size = FS_BLOCK_SIZE;
    g_fs.sb.block_count = FS_BLOCK_COUNT;
    g_fs.sb.inode_count = FS_INODE_COUNT;
    g_fs.sb.data_start = FS_DATA_START;
    g_fs.sb.root_inode = 0;
    g_fs.sb.next_uid = 1;
    memset(g_fs.bitmap, 0, sizeof(g_fs.bitmap));
    for (uint32_t block = 0; block < FS_DATA_START; block++) bit_set(block, 1);
    memset(g_fs.users, 0, sizeof(g_fs.users));
    g_fs.users[0].used = 1;
    g_fs.users[0].uid = 0;
    snprintf(g_fs.users[0].name, sizeof(g_fs.users[0].name), "admin");
    snprintf(g_fs.users[0].password, sizeof(g_fs.users[0].password), "admin");
    fs_inode_t empty[FS_INODE_COUNT];
    memset(empty, 0, sizeof(empty));
    fs_inode_t root = {1, FS_TYPE_DIR, FS_MODE_DEFAULT_DIR, 0, 0, 0, 0,
                       (uint64_t)time(NULL), (uint64_t)time(NULL), {0}};
    empty[0] = root;
    if (io_full(fd, zero, sizeof(zero), 0, 1) == -1 ||
        io_full(fd, empty, sizeof(empty), FS_INODE_OFFSET, 1) == -1) {
        return -1;
    }
    g_fs.fd = fd;
    fs_dirent_t root_entries[2] = {{0, "."}, {0, ".."}};
    if (dir_write(0, root_entries, 2) == -1) return -1;
    return write_metadata();
}

int fs_startup(const char *container_path) {
    fs_state_t previous = g_fs;
    int fd = open(container_path, O_RDWR | O_CLOEXEC);
    int created = 0;
    if (fd == -1 && errno == ENOENT) {
        fd = open(container_path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        created = fd >= 0;
    }
    if (fd == -1) {
        perror(container_path);
        return -1;
    }
    g_fs.fd = fd;
    struct stat info;
    if (fstat(fd, &info) == -1 || !S_ISREG(info.st_mode)) {
        fprintf(stderr, "Filesystem: se requiere un archivo contenedor regular\n");
        goto close_disk;
    }
    if (created) {
        if (initialize_disk(fd) == -1) {
            goto close_disk;
        }
        printf("Filesystem: creado %s (admin/admin)\n", container_path);
    } else if (info.st_size != (off_t)FS_BLOCK_SIZE * FS_BLOCK_COUNT ||
        io_full(fd, &g_fs.sb, sizeof(g_fs.sb), 0, 0) == -1 ||
        g_fs.sb.magic != FS_MAGIC || g_fs.sb.version != FS_VERSION ||
        g_fs.sb.block_size != FS_BLOCK_SIZE || g_fs.sb.block_count != FS_BLOCK_COUNT ||
        g_fs.sb.inode_count != FS_INODE_COUNT || g_fs.sb.data_start != FS_DATA_START ||
        g_fs.sb.root_inode != 0 ||
        io_full(fd, g_fs.users, sizeof(g_fs.users), FS_USERS_OFFSET, 0) == -1 ||
        io_full(fd, g_fs.bitmap, sizeof(g_fs.bitmap), FS_BITMAP_OFFSET, 0) == -1) {
        fprintf(stderr, "Filesystem: contenedor invalido o incompatible\n");
        goto close_disk;
    }
    fs_inode_t root;
    if (read_inode(g_fs.sb.root_inode, &root) == -1 || !root.used || root.type != FS_TYPE_DIR) {
        fprintf(stderr, "Filesystem: i-nodo raiz invalido\n");
        goto close_disk;
    }
    if (previous.mounted) close(previous.fd);
    g_fs.mounted = 1;
    g_fs.uid = FS_UID_GUEST;
    g_fs.cwd = g_fs.sb.root_inode;
    return 0;

close_disk:
    close(fd);
    g_fs = previous;
    return -1;
}

void fs_shutdown(void) {
    if (g_fs.mounted) {
        write_metadata();
        close(g_fs.fd);
        g_fs.fd = -1;
        g_fs.mounted = 0;
    }
}

static int fs_builtin(char *args[]) {
    if (!args || !args[0] || strncmp(args[0], "fs_", 3) != 0) return 0;
    if (strcmp(args[0], "fs_mount") == 0) {
        if (!args[1]) {
            fprintf(stderr, "Uso: fs_mount <contenedor>\n");
        } else {
            fs_startup(args[1]);
        }
        return 1;
    }
    if (strcmp(args[0], "fs_umount") == 0) {
        fs_shutdown();
        puts("Filesystem desmontado");
        return 1;
    }
    if (!g_fs.mounted) {
        fprintf(stderr, "Filesystem: no hay un disco montado\n");
        return 1;
    }
    if (strcmp(args[0], "fs_login") == 0) {
        int user = args[1] ? current_user(args[1]) : -1;
        if (user < 0 || !args[2] || strncmp(g_fs.users[user].password, args[2],
            sizeof(g_fs.users[user].password)) != 0) {
            fprintf(stderr, "Filesystem: credenciales invalidas\n");
            return 1;
        }
        g_fs.uid = g_fs.users[user].uid;
        g_fs.cwd = g_fs.sb.root_inode;
        printf("Sesion iniciada: %s\n", args[1]);
        return 1;
    }
    if (strcmp(args[0], "fs_logout") == 0) {
        g_fs.uid = FS_UID_GUEST;
        g_fs.cwd = g_fs.sb.root_inode;
        puts("Sesion cerrada");
        return 1;
    }
    if (strcmp(args[0], "fs_whoami") == 0) {
        if (g_fs.uid == FS_UID_GUEST) {
            puts("Sin sesion");
            return 1;
        }
        for (size_t i = 0; i < FS_MAX_USERS; i++)
            if (g_fs.users[i].used && g_fs.users[i].uid == g_fs.uid)
                printf("%.*s\n", (int)sizeof(g_fs.users[i].name), g_fs.users[i].name);
        return 1;
    }
    if (g_fs.uid == FS_UID_GUEST) {
        fprintf(stderr, "Filesystem: inicie sesion con fs_login\n");
        return 1;
    }
    if (!args[1] && (strcmp(args[0], "fs_mkdir") == 0 ||
        strcmp(args[0], "fs_touch") == 0 || strcmp(args[0], "fs_cat") == 0 ||
        strcmp(args[0], "fs_rm") == 0)) {
        fprintf(stderr, "Uso: %s <ruta>\n", args[0]);
        return 1;
    }
    if (strcmp(args[0], "fs_mkdir") == 0) { create_node(args[1], FS_TYPE_DIR, FS_MODE_DEFAULT_DIR); return 1; }
    if (strcmp(args[0], "fs_touch") == 0) { create_node(args[1], FS_TYPE_FILE, FS_MODE_DEFAULT_FILE); return 1; }
    if (strcmp(args[0], "fs_write") == 0) {
        if (!args[1] || !args[2]) {
            fprintf(stderr, "Uso: fs_write <ruta> <texto>\n");
            return 1;
        }
        char text[FS_MAX_LINE] = "";
        for (int i = 2; args[i]; i++) {
            if (i > 2) strncat(text, " ", sizeof(text) - strlen(text) - 1);
            strncat(text, args[i], sizeof(text) - strlen(text) - 1);
        }
        write_file(args[1], text);
        return 1;
    }
    if (strcmp(args[0], "fs_cat") == 0) { read_file(args[1]); return 1; }
    if (strcmp(args[0], "fs_ls") == 0) { list_dir(args[1] ? args[1] : "."); return 1; }
    if (strcmp(args[0], "fs_stat") == 0) { print_stat(args[1] ? args[1] : "."); return 1; }
    if (strcmp(args[0], "fs_cd") == 0) {
        uint32_t number;
        fs_inode_t inode;
        if (resolve_path(args[1] ? args[1] : "/", &number) == -1 ||
            read_inode(number, &inode) == -1 || inode.type != FS_TYPE_DIR || !check_mode(&inode, 1)) {
            fprintf(stderr, "Filesystem: directorio no accesible\n");
        } else g_fs.cwd = number;
        return 1;
    }
    if (strcmp(args[0], "fs_rm") == 0) { remove_node(args[1]); return 1; }
    if (strcmp(args[0], "fs_chmod") == 0) {
        uint32_t number;
        fs_inode_t inode;
        if (!args[1] || !args[2] || !args[2][0] || strlen(args[2]) > 4 ||
            strspn(args[2], "01234567") != strlen(args[2]) ||
            strtoul(args[2], NULL, 8) > 0777u) {
            fprintf(stderr, "Uso: fs_chmod <ruta> <modo-octal entre 0000 y 0777>\n");
            return 1;
        }
        if (resolve_path(args[1], &number) == -1 || read_inode(number, &inode) == -1 ||
            (g_fs.uid != FS_UID_ADMIN && inode.uid != g_fs.uid)) {
            fprintf(stderr, "Filesystem: chmod denegado\n");
        } else {
            inode.mode = (uint32_t)strtoul(args[2], NULL, 8);
            if (write_inode(number, &inode) == 0) write_metadata();
        }
        return 1;
    }
    if (strcmp(args[0], "fs_adduser") == 0) {
        if (g_fs.uid != FS_UID_ADMIN) {
            fprintf(stderr, "Filesystem: solo admin puede crear usuarios\n");
            return 1;
        }
        if (!args[1] || !args[2] || strlen(args[1]) >= sizeof(g_fs.users[0].name) ||
            strlen(args[2]) >= sizeof(g_fs.users[0].password)) {
            fprintf(stderr, "Uso: fs_adduser <usuario de hasta 23 caracteres> <clave de hasta 31>\n");
            return 1;
        }
        if (current_user(args[1]) >= 0) {
            fprintf(stderr, "Filesystem: el usuario ya existe\n");
            return 1;
        }
        for (size_t i = 0; i < FS_MAX_USERS; i++) if (!g_fs.users[i].used) {
            g_fs.users[i].used = 1;
            g_fs.users[i].uid = g_fs.sb.next_uid++;
            snprintf(g_fs.users[i].name, sizeof(g_fs.users[i].name), "%s", args[1]);
            snprintf(g_fs.users[i].password, sizeof(g_fs.users[i].password), "%s", args[2]);
            if (write_metadata() == 0) printf("Usuario creado: %s\n", args[1]);
            return 1;
        }
        fprintf(stderr, "Filesystem: limite de usuarios alcanzado\n");
        return 1;
    }
    fprintf(stderr, "Filesystem: comando desconocido '%s'\n", args[0]);
    return 1;
}

int ejecutar_comando_fs(char *args[]) {
    return fs_builtin(args);
}
