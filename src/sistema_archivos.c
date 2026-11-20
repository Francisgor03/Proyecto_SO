#define _POSIX_C_SOURCE 200809L
#include "sistema_archivos.h"
#include "shell.h"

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
#define FS_BITMAP_BYTES ((FS_BLOCK_COUNT + 7u) / 8u)
#define FS_INODE_TABLE_BLOCKS ((FS_INODE_COUNT * sizeof(fs_inode_t) + FS_BLOCK_SIZE - 1u) / FS_BLOCK_SIZE)
#define FS_USERS_OFFSET ((off_t)sizeof(fs_superblock_t))
#define FS_BITMAP_OFFSET ((off_t)FS_BITMAP_BLOCK * FS_BLOCK_SIZE)
#define FS_INODE_OFFSET ((off_t)FS_INODE_TABLE_START * FS_BLOCK_SIZE)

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
    return fsync(g_fs.fd);
}

static int read_inode(uint32_t number, fs_inode_t *inode) {
    if (number >= FS_INODE_COUNT || io_full(g_fs.fd, inode, sizeof(*inode),
        FS_INODE_OFFSET + (off_t)number * sizeof(*inode), 0) == -1) {
        return -1;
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
            bit_set(block, 1);
            if (io_full(g_fs.fd, zero, sizeof(zero), block_offset(block), 1) == -1 ||
                write_metadata() == -1) {
                bit_set(block, 0);
                return -1;
            }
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

static int allocate_inode(void) {
    fs_inode_t inode;
    for (uint32_t i = 0; i < FS_INODE_COUNT; i++) {
        if (read_inode(i, &inode) == -1) {
            return -1;
        }
        if (!inode.used) {
            memset(&inode, 0, sizeof(inode));
            inode.used = 1;
            inode.uid = g_fs.uid;
            inode.gid = g_fs.uid;
            inode.created = inode.modified = (uint64_t)time(NULL);
            if (write_inode(i, &inode) == -1) {
                return -1;
            }
            return (int)i;
        }
    }
    fprintf(stderr, "Filesystem: no hay inodos libres\n");
    return -1;
}

static int check_mode(const fs_inode_t *inode, int operation) {
    unsigned int shift;
    if (g_fs.uid == 0) {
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
    if (read_inode(dir_number, &dir) == -1 || dir.type != FS_TYPE_DIR) {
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
    while (dir.blocks < needed) {
        int block = allocate_block();
        if (block == -1) {
            return -1;
        }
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
            return -1;
        }
    }
    dir.size = (uint32_t)(count * sizeof(*entries));
    dir.modified = (uint64_t)time(NULL);
    if (write_inode(dir_number, &dir) == -1 || write_metadata() == -1) {
        return -1;
    }
    return 0;
}

static int dir_find(uint32_t dir_number, const char *name, fs_dirent_t *found, size_t *index) {
    fs_inode_t dir;
    fs_dirent_t entries[FS_MAX_DIRECT * (FS_BLOCK_SIZE / sizeof(fs_dirent_t))];
    if (read_inode(dir_number, &dir) == -1 || dir.type != FS_TYPE_DIR ||
        dir_read(dir_number, entries, sizeof(entries) / sizeof(entries[0])) == -1) {
        return -1;
    }
    size_t count = dir.size / sizeof(fs_dirent_t);
    for (size_t i = 0; i < count; i++) {
        if (entries[i].inode != 0 && strcmp(entries[i].name, name) == 0) {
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
        snprintf(name, name_size, "%s", copy);
    } else {
        *slash = '\0';
        snprintf(parent, parent_size, "%s", copy[0] ? copy : "/");
        snprintf(name, name_size, "%s", slash + 1);
    }
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
        strlen(name) > FS_NAME_SIZE) {
        return -1;
    }
    return 0;
}

static int resolve_path(const char *path, uint32_t *result) {
    char copy[FS_MAX_LINE];
    char *save = NULL;
    char *part;
    uint32_t current = path[0] == '/' ? g_fs.sb.root_inode : g_fs.cwd;
    if (!path || strlen(path) >= sizeof(copy)) {
        return -1;
    }
    snprintf(copy, sizeof(copy), "%s", path);
    part = strtok_r(copy, "/", &save);
    while (part) {
        fs_dirent_t entry;
        if (strcmp(part, ".") == 0) {
            part = strtok_r(NULL, "/", &save);
            continue;
        }
        if (strcmp(part, "..") == 0) {
            if (dir_find(current, "..", &entry, NULL) == -1) {
                return -1;
            }
            current = entry.inode;
        } else if (dir_find(current, part, &entry, NULL) == -1) {
            return -1;
        } else {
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
    fs_dirent_t entries[FS_MAX_DIRECT * (FS_BLOCK_SIZE / sizeof(fs_dirent_t))];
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
    number = allocate_inode();
    if (number == -1) {
        return -1;
    }
    if (read_inode((uint32_t)number, &inode) == -1) {
        return -1;
    }
    inode.type = type;
    inode.mode = mode;
    if (type == FS_TYPE_DIR) {
        fs_dirent_t initial[2] = {{(uint32_t)number, "."}, {parent_number, ".."}};
        if (dir_write((uint32_t)number, initial, 2) == -1) {
            return -1;
        }
    }
    entries[count].inode = (uint32_t)number;
    snprintf(entries[count].name, sizeof(entries[count].name), "%s", name);
    if (write_inode((uint32_t)number, &inode) == -1 ||
        dir_write(parent_number, entries, count + 1) == -1) {
        return -1;
    }
    return 0;
}

static int current_user(const char *name) {
    for (size_t i = 0; i < FS_MAX_USERS; i++) {
        if (g_fs.users[i].used && strcmp(g_fs.users[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int remove_node(const char *path) {
    char parent_path[FS_MAX_LINE], name[FS_NAME_SIZE + 1];
    uint32_t parent_number, number;
    fs_inode_t inode, parent;
    fs_dirent_t entries[FS_MAX_DIRECT * (FS_BLOCK_SIZE / sizeof(fs_dirent_t))];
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
    if (read_inode(number, &inode) == -1 || !check_mode(&inode, 2)) {
        fprintf(stderr, "Filesystem: acceso denegado\n");
        return -1;
    }
    if (inode.type == FS_TYPE_DIR && inode.size > 2u * sizeof(fs_dirent_t)) {
        fprintf(stderr, "Filesystem: directorio no vacio\n");
        return -1;
    }
    for (uint32_t i = 0; i < inode.blocks; i++) {
        release_block(inode.direct[i]);
    }
    memset(&inode, 0, sizeof(inode));
    count = parent.size / sizeof(fs_dirent_t);
    memmove(&entries[index], &entries[index + 1], (count - index - 1u) * sizeof(*entries));
    memset(&entries[count - 1u], 0, sizeof(*entries));
    if (write_inode(number, &inode) == -1 || dir_write(parent_number, entries, count - 1u) == -1 ||
        write_metadata() == -1) {
        return -1;
    }
    return 0;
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
    while (inode.blocks < needed) {
        int block = allocate_block();
        if (block == -1) return -1;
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
            return -1;
        }
    }
    inode.size = (uint32_t)length;
    inode.modified = (uint64_t)time(NULL);
    return write_inode(number, &inode) == -1 || write_metadata() == -1 ? -1 : 0;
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
    fs_dirent_t entries[FS_MAX_DIRECT * (FS_BLOCK_SIZE / sizeof(fs_dirent_t))];
    if (resolve_path(path ? path : ".", &number) == -1 || read_inode(number, &dir) == -1 ||
        dir.type != FS_TYPE_DIR || !check_mode(&dir, 4) ||
        dir_read(number, entries, sizeof(entries) / sizeof(entries[0])) == -1) {
        fprintf(stderr, "Filesystem: no se puede listar\n");
        return -1;
    }
    size_t count = dir.size / sizeof(fs_dirent_t);
    for (size_t i = 0; i < count; i++) {
        if (entries[i].inode) {
            fs_inode_t entry;
            if (read_inode(entries[i].inode, &entry) == 0) {
                printf("%s%s\n", entries[i].name, entry.type == FS_TYPE_DIR ? "/" : "");
            }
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
    g_fs.uid = 0;
    g_fs.cwd = 0;
    g_fs.mounted = 1;
    if (write_metadata() == -1) return -1;
    fs_dirent_t root_entries[2] = {{0, "."}, {0, ".."}};
    return dir_write(0, root_entries, 2);
}

int fs_startup(const char *container_path) {
    if (g_fs.mounted) {
        fs_shutdown();
    }
    int fd = open(container_path, O_RDWR | O_CREAT, 0644);
    if (fd == -1) {
        perror(container_path);
        return -1;
    }
    g_fs.fd = fd;
    if (lseek(fd, 0, SEEK_END) == 0) {
        if (initialize_disk(fd) == -1) {
            close(fd);
            return -1;
        }
        printf("Filesystem: creado %s (admin/admin)\n", container_path);
        return 0;
    }
    if (io_full(fd, &g_fs.sb, sizeof(g_fs.sb), 0, 0) == -1 ||
        g_fs.sb.magic != FS_MAGIC || g_fs.sb.version != FS_VERSION ||
        io_full(fd, g_fs.users, sizeof(g_fs.users), FS_USERS_OFFSET, 0) == -1 ||
        io_full(fd, g_fs.bitmap, sizeof(g_fs.bitmap), FS_BITMAP_OFFSET, 0) == -1) {
        fprintf(stderr, "Filesystem: contenedor invalido o incompatible\n");
        close(fd);
        g_fs.fd = -1;
        return -1;
    }
    g_fs.mounted = 1;
    g_fs.uid = 0;
    g_fs.cwd = g_fs.sb.root_inode;
    return 0;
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
    if (!args || !args[0]) return 0;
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
    if (!g_fs.mounted) return 0;
    if (strcmp(args[0], "fs_login") == 0) {
        int user = args[1] ? current_user(args[1]) : -1;
        if (user < 0 || !args[2] || strcmp(g_fs.users[user].password, args[2]) != 0) {
            fprintf(stderr, "Filesystem: credenciales invalidas\n");
            return 1;
        }
        g_fs.uid = g_fs.users[user].uid;
        printf("Sesion iniciada: %s\n", g_fs.users[user].name);
        return 1;
    }
    if (strcmp(args[0], "fs_whoami") == 0) {
        for (size_t i = 0; i < FS_MAX_USERS; i++)
            if (g_fs.users[i].used && g_fs.users[i].uid == g_fs.uid) printf("%s\n", g_fs.users[i].name);
        return 1;
    }
    if (strcmp(args[0], "fs_mkdir") == 0) { create_node(args[1], FS_TYPE_DIR, FS_MODE_DEFAULT_DIR); return 1; }
    if (strcmp(args[0], "fs_touch") == 0) { create_node(args[1], FS_TYPE_FILE, FS_MODE_DEFAULT_FILE); return 1; }
    if (strcmp(args[0], "fs_write") == 0) {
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
        char *end = NULL;
        unsigned long mode = args[2] ? strtoul(args[2], &end, 8) : 0;
        if (!args[1] || !args[2] || !end || *end || resolve_path(args[1], &number) == -1 ||
            read_inode(number, &inode) == -1 || (g_fs.uid != 0 && inode.uid != g_fs.uid)) {
            fprintf(stderr, "Filesystem: chmod denegado\n");
        } else {
            inode.mode = (uint32_t)mode;
            write_inode(number, &inode);
            write_metadata();
        }
        return 1;
    }
    if (strcmp(args[0], "fs_adduser") == 0) {
        if (g_fs.uid != 0 || !args[1] || !args[2]) {
            fprintf(stderr, "Filesystem: solo admin puede crear usuarios\n");
            return 1;
        }
        for (size_t i = 0; i < FS_MAX_USERS; i++) if (!g_fs.users[i].used) {
            g_fs.users[i].used = 1;
            g_fs.users[i].uid = g_fs.sb.next_uid++;
            snprintf(g_fs.users[i].name, sizeof(g_fs.users[i].name), "%s", args[1]);
            snprintf(g_fs.users[i].password, sizeof(g_fs.users[i].password), "%s", args[2]);
            write_metadata();
            printf("Usuario creado: %s\n", args[1]);
            return 1;
        }
        fprintf(stderr, "Filesystem: limite de usuarios alcanzado\n");
        return 1;
    }
    return 0;
}

int ejecutar_comando_fs(char *args[]) {
    return fs_builtin(args);
}
