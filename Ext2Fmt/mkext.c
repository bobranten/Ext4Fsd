/*
 * mkext.c: creation of ext2, ext3 and ext4 filesystems.
 *
 * The result is what mke2fs creates with the following features, all of them
 * are supported for writing by the driver:
 *
 *   ext2: ext_attr dir_index filetype sparse_super large_file
 *   ext3: ext2 + has_journal
 *   ext4: ext3 + extent 64bit huge_file dir_nlink extra_isize metadata_csum
 *
 * Every group holds its own bitmaps and inode table:
 *
 *   [superblock, group descriptors] block bitmap, inode bitmap, inode table
 *
 * and the few data blocks that are needed (the root directory, lost+found
 * and the journal) are allocated in order from the first group on. That way
 * the used blocks of a group are always one run at the start of the group.
 *
 * The code assumes a little endian cpu.
 */

#include <stdlib.h>
#include <string.h>
#include "mkext.h"

#define SB_OFFSET               1024
#define SB_SIZE                 1024
#define INODE_SIZE              256
#define EXTRA_ISIZE             32
#define ROOT_INO                2
#define JOURNAL_INO             8
#define LPF_INO                 11      /* lost+found, first normal inode */
#define N_BLOCKS                15
#define NDIR_BLOCKS             12
#define MAX_JOURNAL_BLOCKS      32768
#define MAX_RUNS                64
#define MAX_INDEX_BLOCKS        160     /* 1 + 1 + 32768 / 256, rounded up */
#define IO_SIZE                 (1024 * 1024)

#define COMPAT_HAS_JOURNAL      0x0004
#define COMPAT_EXT_ATTR         0x0008
#define COMPAT_DIR_INDEX        0x0020
#define INCOMPAT_FILETYPE       0x0002
#define INCOMPAT_EXTENTS        0x0040
#define INCOMPAT_64BIT          0x0080
#define RO_COMPAT_SPARSE_SUPER  0x0001
#define RO_COMPAT_LARGE_FILE    0x0002
#define RO_COMPAT_HUGE_FILE     0x0008
#define RO_COMPAT_DIR_NLINK     0x0020
#define RO_COMPAT_EXTRA_ISIZE   0x0040
#define RO_COMPAT_METADATA_CSUM 0x0400

#define BG_ITABLE_ZEROED        0x0004
#define INODE_EXTENTS_FL        0x00080000
#define EXTENT_MAGIC            0xF30A
#define JBD_MAGIC               0x98393BC0      /* 0xC03B3998 big endian */

#define MODE_DIR_755            0040755
#define MODE_DIR_700            0040700
#define MODE_REG_600            0100600

/* on disk structures, all fields are naturally aligned */

typedef struct {
    uint32_t    s_inodes_count;             /* 000 */
    uint32_t    s_blocks_count_lo;
    uint32_t    s_r_blocks_count_lo;
    uint32_t    s_free_blocks_count_lo;
    uint32_t    s_free_inodes_count;        /* 010 */
    uint32_t    s_first_data_block;
    uint32_t    s_log_block_size;
    uint32_t    s_log_cluster_size;
    uint32_t    s_blocks_per_group;         /* 020 */
    uint32_t    s_clusters_per_group;
    uint32_t    s_inodes_per_group;
    uint32_t    s_mtime;
    uint32_t    s_wtime;                    /* 030 */
    uint16_t    s_mnt_count;
    uint16_t    s_max_mnt_count;
    uint16_t    s_magic;
    uint16_t    s_state;
    uint16_t    s_errors;
    uint16_t    s_minor_rev_level;
    uint32_t    s_lastcheck;                /* 040 */
    uint32_t    s_checkinterval;
    uint32_t    s_creator_os;
    uint32_t    s_rev_level;
    uint16_t    s_def_resuid;               /* 050 */
    uint16_t    s_def_resgid;
    uint32_t    s_first_ino;
    uint16_t    s_inode_size;
    uint16_t    s_block_group_nr;
    uint32_t    s_feature_compat;
    uint32_t    s_feature_incompat;         /* 060 */
    uint32_t    s_feature_ro_compat;
    uint8_t     s_uuid[16];                 /* 068 */
    char        s_volume_name[16];          /* 078 */
    char        s_last_mounted[64];         /* 088 */
    uint32_t    s_algorithm_usage_bitmap;   /* 0C8 */
    uint8_t     s_prealloc_blocks;
    uint8_t     s_prealloc_dir_blocks;
    uint16_t    s_reserved_gdt_blocks;
    uint8_t     s_journal_uuid[16];         /* 0D0 */
    uint32_t    s_journal_inum;             /* 0E0 */
    uint32_t    s_journal_dev;
    uint32_t    s_last_orphan;
    uint8_t     s_hash_seed[16];            /* 0EC */
    uint8_t     s_def_hash_version;         /* 0FC */
    uint8_t     s_jnl_backup_type;
    uint16_t    s_desc_size;
    uint32_t    s_default_mount_opts;       /* 100 */
    uint32_t    s_first_meta_bg;
    uint32_t    s_mkfs_time;
    uint32_t    s_jnl_blocks[17];           /* 10C */
    uint32_t    s_blocks_count_hi;          /* 150 */
    uint32_t    s_r_blocks_count_hi;
    uint32_t    s_free_blocks_count_hi;
    uint16_t    s_min_extra_isize;
    uint16_t    s_want_extra_isize;
    uint32_t    s_flags;                    /* 160 */
    uint8_t     s_reserved1[0x175 - 0x164];
    uint8_t     s_checksum_type;            /* 175 */
    uint8_t     s_reserved2[0x274 - 0x176];
    uint8_t     s_wtime_hi;                 /* 274 */
    uint8_t     s_mtime_hi;
    uint8_t     s_mkfs_time_hi;
    uint8_t     s_lastcheck_hi;
    uint8_t     s_reserved3[0x3FC - 0x278];
    uint32_t    s_checksum;                 /* 3FC */
} SUPER;

typedef struct {
    uint32_t    bg_block_bitmap_lo;
    uint32_t    bg_inode_bitmap_lo;
    uint32_t    bg_inode_table_lo;
    uint16_t    bg_free_blocks_count_lo;
    uint16_t    bg_free_inodes_count_lo;
    uint16_t    bg_used_dirs_count_lo;
    uint16_t    bg_flags;
    uint32_t    bg_exclude_bitmap_lo;
    uint16_t    bg_block_bitmap_csum_lo;
    uint16_t    bg_inode_bitmap_csum_lo;
    uint16_t    bg_itable_unused_lo;
    uint16_t    bg_checksum;
    /* only when the 64bit feature is set */
    uint32_t    bg_block_bitmap_hi;
    uint32_t    bg_inode_bitmap_hi;
    uint32_t    bg_inode_table_hi;
    uint16_t    bg_free_blocks_count_hi;
    uint16_t    bg_free_inodes_count_hi;
    uint16_t    bg_used_dirs_count_hi;
    uint16_t    bg_itable_unused_hi;
    uint32_t    bg_exclude_bitmap_hi;
    uint16_t    bg_block_bitmap_csum_hi;
    uint16_t    bg_inode_bitmap_csum_hi;
    uint32_t    bg_reserved;
} GROUP_DESC;

typedef struct {
    uint16_t    i_mode;                     /* 00 */
    uint16_t    i_uid;
    uint32_t    i_size_lo;
    uint32_t    i_atime;
    uint32_t    i_ctime;
    uint32_t    i_mtime;                    /* 10 */
    uint32_t    i_dtime;
    uint16_t    i_gid;
    uint16_t    i_links_count;
    uint32_t    i_blocks_lo;
    uint32_t    i_flags;                    /* 20 */
    uint32_t    i_version;
    uint32_t    i_block[N_BLOCKS];          /* 28 */
    uint32_t    i_generation;               /* 64 */
    uint32_t    i_file_acl_lo;
    uint32_t    i_size_high;
    uint32_t    i_obso_faddr;               /* 70 */
    uint16_t    i_blocks_high;
    uint16_t    i_file_acl_high;
    uint16_t    i_uid_high;
    uint16_t    i_gid_high;
    uint16_t    i_checksum_lo;
    uint16_t    i_reserved;
    uint16_t    i_extra_isize;              /* 80 */
    uint16_t    i_checksum_hi;
    uint32_t    i_ctime_extra;
    uint32_t    i_mtime_extra;
    uint32_t    i_atime_extra;
    uint32_t    i_crtime;                   /* 90 */
    uint32_t    i_crtime_extra;
    uint8_t     i_space[INODE_SIZE - 0x98];
} INODE;

typedef struct {
    uint16_t    eh_magic;
    uint16_t    eh_entries;
    uint16_t    eh_max;
    uint16_t    eh_depth;
    uint32_t    eh_generation;
} EXTENT_HEADER;

typedef struct {
    uint32_t    ee_block;
    uint16_t    ee_len;
    uint16_t    ee_start_hi;
    uint32_t    ee_start_lo;
} EXTENT;

typedef struct {
    uint32_t    ei_block;
    uint32_t    ei_leaf_lo;
    uint16_t    ei_leaf_hi;
    uint16_t    ei_unused;
} EXTENT_INDEX;

/* break the compilation if a structure has the wrong size */
typedef char CHECK_SUPER[sizeof(SUPER) == SB_SIZE ? 1 : -1];
typedef char CHECK_DESC[sizeof(GROUP_DESC) == 64 ? 1 : -1];
typedef char CHECK_INODE[sizeof(INODE) == INODE_SIZE ? 1 : -1];

/* consecutive blocks */
typedef struct {
    uint64_t    Start;
    uint32_t    Count;
} RUN;

typedef struct {
    const MKEXT_PARAMS *P;

    uint32_t    BlockSize;
    uint32_t    FirstBlock;         /* s_first_data_block */
    uint64_t    Blocks;
    uint32_t    Groups;
    uint32_t    BlocksPerGroup;
    uint32_t    InodesPerGroup;
    uint32_t    ItableBlocks;
    uint32_t    DescSize;
    uint32_t    GdtBlocks;

    int         Csum;               /* metadata_csum is enabled */
    uint32_t    Seed;               /* seed of the metadata checksums */

    /* allocator: all groups before AllocGroup are full */
    uint32_t    AllocGroup;
    uint32_t    AllocUsed;

    uint64_t    RootBlock;
    uint64_t    LpfBlock;
    uint32_t    LpfBlocks;

    uint32_t    JournalBlocks;
    uint32_t    IndexCount;         /* mapping blocks of the journal */
    uint32_t    RunCount;
    uint64_t    Index[MAX_INDEX_BLOCKS];
    RUN         Runs[MAX_RUNS];

    uint8_t    *Gdt;                /* GdtBlocks blocks */
    uint8_t    *Block;              /* one block */
    uint8_t    *Zero;               /* IO_SIZE zeroes */
    SUPER       Super;
} MKEXT;

/*
 * crc32c
 */

static uint32_t Crc32c(uint32_t crc, const void *Buffer, size_t Length)
{
    /* the table for 4 bits at a time, polynomial 0x82F63B78 */
    static const uint32_t Table[16] = {
        0x00000000, 0x105EC76F, 0x20BD8EDE, 0x30E349B1,
        0x417B1DBC, 0x5125DAD3, 0x61C69362, 0x7198540D,
        0x82F63B78, 0x92A8FC17, 0xA24BB5A6, 0xB21572C9,
        0xC38D26C4, 0xD3D3E1AB, 0xE330A81A, 0xF36E6F75
    };
    const uint8_t *p = (const uint8_t *)Buffer;

    while (Length--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ Table[crc & 15];
        crc = (crc >> 4) ^ Table[crc & 15];
    }

    return crc;
}

static uint32_t Swap32(uint32_t v)
{
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}

/*
 * layout
 */

static int IsPowerOf(uint32_t n, uint32_t Base)
{
    while (n % Base == 0) {
        n /= Base;
    }
    return n == 1;
}

/* sparse_super: the groups holding a copy of the superblock */
static int HasSuper(uint32_t Group)
{
    return Group <= 1 || IsPowerOf(Group, 3) ||
           IsPowerOf(Group, 5) || IsPowerOf(Group, 7);
}

static uint64_t GroupStart(const MKEXT *Fs, uint32_t Group)
{
    return Fs->FirstBlock + (uint64_t)Group * Fs->BlocksPerGroup;
}

static uint32_t GroupBlocks(const MKEXT *Fs, uint32_t Group)
{
    if (Group == Fs->Groups - 1) {
        return (uint32_t)(Fs->Blocks - GroupStart(Fs, Group));
    }
    return Fs->BlocksPerGroup;
}

/* first bitmap of the group, relative to the start of the group */
static uint32_t GroupBitmap(const MKEXT *Fs, uint32_t Group)
{
    return HasSuper(Group) ? 1 + Fs->GdtBlocks : 0;
}

static uint32_t GroupOverhead(const MKEXT *Fs, uint32_t Group)
{
    return GroupBitmap(Fs, Group) + 2 + Fs->ItableBlocks;
}

/* number of blocks in use, they are always at the start of the group */
static uint32_t GroupUsed(const MKEXT *Fs, uint32_t Group)
{
    if (Group < Fs->AllocGroup) {
        return GroupBlocks(Fs, Group);
    }
    if (Group == Fs->AllocGroup) {
        return Fs->AllocUsed;
    }
    return GroupOverhead(Fs, Group);
}

/* allocate up to Count consecutive blocks */
static uint32_t Allocate(MKEXT *Fs, uint32_t Count, uint64_t *Start)
{
    uint32_t Free;

    while ((Free = GroupBlocks(Fs, Fs->AllocGroup) - Fs->AllocUsed) == 0) {
        if (Fs->AllocGroup + 1 >= Fs->Groups) {
            return 0;
        }
        Fs->AllocGroup++;
        Fs->AllocUsed = GroupOverhead(Fs, Fs->AllocGroup);
    }

    if (Count > Free) {
        Count = Free;
    }
    *Start = GroupStart(Fs, Fs->AllocGroup) + Fs->AllocUsed;
    Fs->AllocUsed += Count;

    return Count;
}

static int LayoutGroups(MKEXT *Fs)
{
    const MKEXT_PARAMS *P = Fs->P;
    uint64_t MB = 1024 * 1024, TB = MB * MB;
    uint64_t Groups, Inodes, PerGroup;
    uint32_t InodesPerBlock, Ratio;

    if (P->Version < 2 || P->Version > 4 ||
        P->SectorSize < 512 || P->SectorSize > 4096 ||
        (P->SectorSize & (P->SectorSize - 1))) {
        return MKEXT_ERR_PARAM;
    }

    /* the same defaults as mke2fs */
    Fs->BlockSize = P->BlockSize;
    if (Fs->BlockSize == 0) {
        Fs->BlockSize = P->VolumeSize < 512 * MB ? 1024 : 4096;
        if (Fs->BlockSize < P->SectorSize) {
            Fs->BlockSize = P->SectorSize;
        }
    }
    if ((Fs->BlockSize != 1024 && Fs->BlockSize != 2048 &&
         Fs->BlockSize != 4096) || Fs->BlockSize < P->SectorSize) {
        return MKEXT_ERR_PARAM;
    }

    if (P->VolumeSize < 3 * MB) {
        Ratio = 8192;
    } else if (P->VolumeSize < 512 * MB) {
        Ratio = 4096;
    } else if (P->VolumeSize < 4 * TB) {
        Ratio = 16384;
    } else if (P->VolumeSize < 16 * TB) {
        Ratio = 32768;
    } else {
        Ratio = 65536;
    }

    Fs->FirstBlock = Fs->BlockSize == 1024 ? 1 : 0;
    Fs->BlocksPerGroup = Fs->BlockSize * 8;
    Fs->DescSize = P->Version == 4 ? 64 : 32;
    Fs->Csum = P->Version == 4;
    Fs->Blocks = P->VolumeSize / Fs->BlockSize;

    /* 32-bit block numbers without the 64bit feature */
    if (P->Version != 4 && Fs->Blocks > 0xFFFFFFFF) {
        return MKEXT_ERR_LARGE;
    }

    InodesPerBlock = Fs->BlockSize / INODE_SIZE;

    for (;;) {

        uint32_t Last;

        if (Fs->Blocks <= Fs->FirstBlock) {
            return MKEXT_ERR_SMALL;
        }

        Groups = (Fs->Blocks - Fs->FirstBlock + Fs->BlocksPerGroup - 1) /
                 Fs->BlocksPerGroup;
        if (Groups > 0x7FFFFFFF) {
            return MKEXT_ERR_LARGE;
        }
        Fs->Groups = (uint32_t)Groups;

        /* the descriptors must leave room for the rest of the group */
        Groups = (Groups * Fs->DescSize + Fs->BlockSize - 1) / Fs->BlockSize;
        if (Groups > Fs->BlocksPerGroup / 2) {
            return MKEXT_ERR_LARGE;
        }
        Fs->GdtBlocks = (uint32_t)Groups;

        Inodes = Fs->Blocks * Fs->BlockSize / Ratio;
        if (Inodes > 0xFFFFFFFF) {
            Inodes = 0xFFFFFFFF;
        }
        PerGroup = (Inodes + Fs->Groups - 1) / Fs->Groups;
        if (PerGroup < 16) {
            PerGroup = 16;
        }
        /* fill the inode table blocks, and whole bytes of the bitmap */
        InodesPerBlock = InodesPerBlock < 8 ? 8 : InodesPerBlock;
        PerGroup = (PerGroup + InodesPerBlock - 1) /
                   InodesPerBlock * InodesPerBlock;
        if (PerGroup > Fs->BlocksPerGroup) {
            PerGroup = Fs->BlocksPerGroup;
        }
        while (PerGroup * Fs->Groups > 0xFFFFFFFF) {
            PerGroup -= InodesPerBlock;
        }
        Fs->InodesPerGroup = (uint32_t)PerGroup;
        Fs->ItableBlocks = Fs->InodesPerGroup * INODE_SIZE / Fs->BlockSize;

        /* leave out a last group that has no room for data */
        Last = Fs->Groups - 1;
        if (GroupBlocks(Fs, Last) >= GroupOverhead(Fs, Last) + 50) {
            break;
        }
        Fs->Blocks = GroupStart(Fs, Last);
    }

    return MKEXT_OK;
}

static uint32_t JournalSize(uint64_t Blocks)
{
    if (Blocks < 32768) {
        return 1024;
    }
    if (Blocks < 256 * 1024) {
        return 4096;
    }
    if (Blocks < 512 * 1024) {
        return 8192;
    }
    if (Blocks < 4096 * 1024) {
        return 16384;
    }
    return MAX_JOURNAL_BLOCKS;
}

static int LayoutData(MKEXT *Fs)
{
    uint32_t Left, Count, Pointers = Fs->BlockSize / 4;

    Fs->AllocGroup = 0;
    Fs->AllocUsed = GroupOverhead(Fs, 0);

    if (Allocate(Fs, 1, &Fs->RootBlock) != 1) {
        return MKEXT_ERR_SMALL;
    }

    /* 16 KB like mke2fs, but not more than fits without indirect blocks */
    Fs->LpfBlocks = 16384 / Fs->BlockSize;
    if (Fs->LpfBlocks > NDIR_BLOCKS) {
        Fs->LpfBlocks = NDIR_BLOCKS;
    }
    if (Allocate(Fs, Fs->LpfBlocks, &Fs->LpfBlock) != Fs->LpfBlocks) {
        return MKEXT_ERR_SMALL;
    }

    if (Fs->P->Version == 2) {
        return MKEXT_OK;
    }

    if (Fs->Blocks < 2048) {
        return MKEXT_ERR_SMALL;
    }
    Fs->JournalBlocks = JournalSize(Fs->Blocks);

    if (Fs->P->Version == 3) {
        /* one indirect block, one double indirect block and its children */
        Left = Fs->JournalBlocks - NDIR_BLOCKS - Pointers;
        Fs->IndexCount = 2 + (Left + Pointers - 1) / Pointers;
        for (Count = 0; Count < Fs->IndexCount; Count++) {
            if (Allocate(Fs, 1, &Fs->Index[Count]) != 1) {
                return MKEXT_ERR_SMALL;
            }
        }
    }

    for (Left = Fs->JournalBlocks; Left; Left -= Count) {
        if (Fs->RunCount == MAX_RUNS) {
            return MKEXT_ERR_PARAM;
        }
        Count = Allocate(Fs, Left, &Fs->Runs[Fs->RunCount].Start);
        if (Count == 0) {
            return MKEXT_ERR_SMALL;
        }
        Fs->Runs[Fs->RunCount++].Count = Count;
    }

    if (Fs->P->Version == 4 && Fs->RunCount > 4) {
        /* the extents do not fit in the inode, they need a leaf block */
        if (Allocate(Fs, 1, &Fs->Index[0]) != 1) {
            return MKEXT_ERR_SMALL;
        }
        Fs->IndexCount = 1;
    }

    return MKEXT_OK;
}

/*
 * disk access
 */

static int WriteBlocks(MKEXT *Fs, uint64_t Block, const void *Buffer,
                       uint32_t Count)
{
    const uint8_t *p = (const uint8_t *)Buffer;
    uint32_t Max = IO_SIZE / Fs->BlockSize;
    int rc = 0;

    while (Count && rc == 0) {
        uint32_t n = Count < Max ? Count : Max;
        rc = Fs->P->Write(Fs->P->Context, Block * Fs->BlockSize, p,
                          n * Fs->BlockSize);
        p += (size_t)n * Fs->BlockSize;
        Block += n;
        Count -= n;
    }

    return rc;
}

static int ZeroBlocks(MKEXT *Fs, uint64_t Block, uint32_t Count)
{
    uint32_t Max = IO_SIZE / Fs->BlockSize;
    int rc = 0;

    while (Count && rc == 0) {
        uint32_t n = Count < Max ? Count : Max;
        rc = WriteBlocks(Fs, Block, Fs->Zero, n);
        Block += n;
        Count -= n;
    }

    return rc;
}

/* Done of Total in the range From to To percent */
static int Progress(MKEXT *Fs, uint64_t Done, uint64_t Total,
                    unsigned From, unsigned To)
{
    if (Fs->P->Progress == NULL) {
        return 0;
    }
    return Fs->P->Progress(Fs->P->Context,
                           From + (unsigned)(Done * (To - From) / Total));
}

/* overwrite the whole volume */
static int ZeroVolume(MKEXT *Fs)
{
    uint64_t Size = Fs->P->VolumeSize & ~(uint64_t)(Fs->P->SectorSize - 1);
    uint64_t Offset;
    uint32_t Length;
    int rc = 0;

    for (Offset = 0; Offset < Size && rc == 0; Offset += Length) {
        Length = Size - Offset < IO_SIZE ? (uint32_t)(Size - Offset) : IO_SIZE;
        rc = Fs->P->Write(Fs->P->Context, Offset, Fs->Zero, Length);
        if (rc == 0) {
            rc = Progress(Fs, Offset, Size, 0, 90);
        }
    }

    return rc;
}

/* remove signatures of other filesystems, and our own old superblock */
static int WipeSignatures(MKEXT *Fs)
{
    uint64_t Size = Fs->P->VolumeSize & ~(uint64_t)(Fs->P->SectorSize - 1);
    uint32_t Length = Size < IO_SIZE ? (uint32_t)Size : IO_SIZE;
    int rc;

    rc = Fs->P->Write(Fs->P->Context, 0, Fs->Zero, Length);
    if (rc == 0) {
        Length = Size < 65536 ? (uint32_t)Size : 65536;
        rc = Fs->P->Write(Fs->P->Context, Size - Length, Fs->Zero, Length);
    }
    return rc;
}

/*
 * bitmaps and group descriptors
 */

/* set the first Used bits, and the bits after Valid */
static void BuildBitmap(MKEXT *Fs, uint32_t Used, uint32_t Valid)
{
    uint32_t i, Bits = Fs->BlockSize * 8;

    memset(Fs->Block, 0, Fs->BlockSize);
    memset(Fs->Block, 0xFF, Used / 8);
    for (i = Used & ~7u; i < Used; i++) {
        Fs->Block[i / 8] |= 1 << (i % 8);
    }
    for (i = Valid; i < Bits && (i % 8); i++) {
        Fs->Block[i / 8] |= 1 << (i % 8);
    }
    if (i < Bits) {
        memset(Fs->Block + i / 8, 0xFF, (Bits - i) / 8);
    }
}

static void BuildBlockBitmap(MKEXT *Fs, uint32_t Group)
{
    BuildBitmap(Fs, GroupUsed(Fs, Group), GroupBlocks(Fs, Group));
}

static void BuildInodeBitmap(MKEXT *Fs, uint32_t Group)
{
    BuildBitmap(Fs, Group == 0 ? LPF_INO : 0, Fs->InodesPerGroup);
}

static void BuildDescriptors(MKEXT *Fs)
{
    uint32_t g, Free, FreeInodes, crc;
    uint64_t Bitmap;
    GROUP_DESC d;

    for (g = 0; g < Fs->Groups; g++) {

        Bitmap = GroupStart(Fs, g) + GroupBitmap(Fs, g);
        Free = GroupBlocks(Fs, g) - GroupUsed(Fs, g);
        FreeInodes = Fs->InodesPerGroup - (g == 0 ? LPF_INO : 0);

        memset(&d, 0, sizeof(d));
        d.bg_block_bitmap_lo = (uint32_t)Bitmap;
        d.bg_block_bitmap_hi = (uint32_t)(Bitmap >> 32);
        d.bg_inode_bitmap_lo = (uint32_t)(Bitmap + 1);
        d.bg_inode_bitmap_hi = (uint32_t)((Bitmap + 1) >> 32);
        d.bg_inode_table_lo = (uint32_t)(Bitmap + 2);
        d.bg_inode_table_hi = (uint32_t)((Bitmap + 2) >> 32);
        d.bg_free_blocks_count_lo = (uint16_t)Free;
        d.bg_free_inodes_count_lo = (uint16_t)FreeInodes;
        d.bg_used_dirs_count_lo = g == 0 ? 2 : 0;

        if (Fs->Csum) {
            d.bg_flags = BG_ITABLE_ZEROED;
            d.bg_itable_unused_lo = (uint16_t)FreeInodes;

            BuildBlockBitmap(Fs, g);
            crc = Crc32c(Fs->Seed, Fs->Block, Fs->BlocksPerGroup / 8);
            d.bg_block_bitmap_csum_lo = (uint16_t)crc;
            d.bg_block_bitmap_csum_hi = (uint16_t)(crc >> 16);

            BuildInodeBitmap(Fs, g);
            crc = Crc32c(Fs->Seed, Fs->Block, Fs->InodesPerGroup / 8);
            d.bg_inode_bitmap_csum_lo = (uint16_t)crc;
            d.bg_inode_bitmap_csum_hi = (uint16_t)(crc >> 16);

            crc = Crc32c(Fs->Seed, &g, sizeof(g));
            d.bg_checksum = (uint16_t)Crc32c(crc, &d, Fs->DescSize);
        }

        memcpy(Fs->Gdt + (size_t)g * Fs->DescSize, &d, Fs->DescSize);
    }
}

/*
 * inodes
 */

static uint32_t InodeSeed(const MKEXT *Fs, uint32_t Ino)
{
    uint32_t Generation = 0;

    return Crc32c(Crc32c(Fs->Seed, &Ino, sizeof(Ino)),
                  &Generation, sizeof(Generation));
}

static void InitInode(const MKEXT *Fs, INODE *Inode, uint16_t Mode,
                      uint16_t Links, uint32_t Blocks, uint32_t IndexBlocks)
{
    uint32_t Now = (uint32_t)Fs->P->Now;
    uint32_t Epoch = (uint32_t)(Fs->P->Now >> 32) & 3;

    /* the seconds are signed, the epoch counts from there */
    if (Now & 0x80000000) {
        Epoch = (Epoch + 1) & 3;
    }

    Inode->i_mode = Mode;
    Inode->i_links_count = Links;
    Inode->i_size_lo = Blocks * Fs->BlockSize;
    Inode->i_blocks_lo = (Blocks + IndexBlocks) * (Fs->BlockSize / 512);
    Inode->i_atime = Inode->i_ctime = Inode->i_mtime = Inode->i_crtime = Now;
    Inode->i_atime_extra = Inode->i_ctime_extra = Epoch;
    Inode->i_mtime_extra = Inode->i_crtime_extra = Epoch;
    Inode->i_extra_isize = EXTRA_ISIZE;
}

/* store the extents, returns the header */
static void BuildExtents(EXTENT_HEADER *Header, uint32_t Max,
                         const RUN *Runs, uint32_t Count)
{
    EXTENT *Extent = (EXTENT *)(Header + 1);
    uint32_t i, Logical = 0;

    Header->eh_magic = EXTENT_MAGIC;
    Header->eh_entries = (uint16_t)Count;
    Header->eh_max = (uint16_t)Max;

    for (i = 0; i < Count; i++) {
        Extent[i].ee_block = Logical;
        Extent[i].ee_len = (uint16_t)Runs[i].Count;
        Extent[i].ee_start_hi = (uint16_t)(Runs[i].Start >> 32);
        Extent[i].ee_start_lo = (uint32_t)Runs[i].Start;
        Logical += Runs[i].Count;
    }
}

static void MapDirectory(const MKEXT *Fs, INODE *Inode, uint64_t Start,
                         uint32_t Count)
{
    RUN Run;
    uint32_t i;

    if (Fs->P->Version == 4) {
        Run.Start = Start;
        Run.Count = Count;
        Inode->i_flags = INODE_EXTENTS_FL;
        BuildExtents((EXTENT_HEADER *)Inode->i_block, 4, &Run, 1);
    } else {
        for (i = 0; i < Count; i++) {
            Inode->i_block[i] = (uint32_t)Start + i;
        }
    }
}

/* block number of a block in the journal */
static uint32_t JournalBlock(const MKEXT *Fs, uint32_t Logical)
{
    uint32_t i = 0;

    if (Logical >= Fs->JournalBlocks) {
        return 0;
    }
    while (Logical >= Fs->Runs[i].Count) {
        Logical -= Fs->Runs[i++].Count;
    }
    return (uint32_t)Fs->Runs[i].Start + Logical;
}

static void MapJournal(const MKEXT *Fs, INODE *Inode)
{
    uint32_t i;

    if (Fs->P->Version == 4) {

        EXTENT_HEADER *Header = (EXTENT_HEADER *)Inode->i_block;

        Inode->i_flags = INODE_EXTENTS_FL;
        if (Fs->IndexCount) {
            EXTENT_INDEX *Index = (EXTENT_INDEX *)(Header + 1);
            Header->eh_magic = EXTENT_MAGIC;
            Header->eh_entries = 1;
            Header->eh_max = 4;
            Header->eh_depth = 1;
            Index->ei_leaf_lo = (uint32_t)Fs->Index[0];
            Index->ei_leaf_hi = (uint16_t)(Fs->Index[0] >> 32);
        } else {
            BuildExtents(Header, 4, Fs->Runs, Fs->RunCount);
        }

    } else {

        for (i = 0; i < NDIR_BLOCKS; i++) {
            Inode->i_block[i] = JournalBlock(Fs, i);
        }
        Inode->i_block[NDIR_BLOCKS] = (uint32_t)Fs->Index[0];
        Inode->i_block[NDIR_BLOCKS + 1] = (uint32_t)Fs->Index[1];
    }
}

static int WriteJournalMap(MKEXT *Fs)
{
    uint32_t i, n, Logical, Pointers = Fs->BlockSize / 4;
    uint32_t *Pointer = (uint32_t *)Fs->Block;
    int rc = 0;

    if (Fs->P->Version == 4) {

        uint32_t Max = (Fs->BlockSize - sizeof(EXTENT_HEADER)) /
                       sizeof(EXTENT);
        uint32_t Tail = sizeof(EXTENT_HEADER) + Max * sizeof(EXTENT);

        if (Fs->IndexCount == 0) {
            return 0;
        }
        memset(Fs->Block, 0, Fs->BlockSize);
        BuildExtents((EXTENT_HEADER *)Fs->Block, Max, Fs->Runs, Fs->RunCount);
        *(uint32_t *)(Fs->Block + Tail) =
            Crc32c(InodeSeed(Fs, JOURNAL_INO), Fs->Block, Tail);
        return WriteBlocks(Fs, Fs->Index[0], Fs->Block, 1);
    }

    /* Index[0] is the indirect block, Index[1] the double indirect block
       and the others are the indirect blocks that Index[1] points to */
    Logical = NDIR_BLOCKS;
    for (i = 0; i < Fs->IndexCount && rc == 0; i++) {
        memset(Fs->Block, 0, Fs->BlockSize);
        if (i == 1) {
            for (n = 2; n < Fs->IndexCount; n++) {
                Pointer[n - 2] = (uint32_t)Fs->Index[n];
            }
        } else {
            for (n = 0; n < Pointers; n++) {
                Pointer[n] = JournalBlock(Fs, Logical++);
            }
        }
        rc = WriteBlocks(Fs, Fs->Index[i], Fs->Block, 1);
    }

    return rc;
}

static int WriteInodes(MKEXT *Fs)
{
    uint32_t Blocks = (LPF_INO * INODE_SIZE + Fs->BlockSize - 1) /
                      Fs->BlockSize;
    uint64_t Table = GroupStart(Fs, 0) + GroupBitmap(Fs, 0) + 2;
    uint32_t Ino, crc;
    INODE *Inodes;
    int rc;

    Inodes = (INODE *)calloc(Blocks, Fs->BlockSize);
    if (Inodes == NULL) {
        return MKEXT_ERR_MEMORY;
    }

    InitInode(Fs, &Inodes[ROOT_INO - 1], MODE_DIR_755, 3, 1, 0);
    MapDirectory(Fs, &Inodes[ROOT_INO - 1], Fs->RootBlock, 1);

    InitInode(Fs, &Inodes[LPF_INO - 1], MODE_DIR_700, 2, Fs->LpfBlocks, 0);
    MapDirectory(Fs, &Inodes[LPF_INO - 1], Fs->LpfBlock, Fs->LpfBlocks);

    if (Fs->JournalBlocks) {
        INODE *Journal = &Inodes[JOURNAL_INO - 1];

        InitInode(Fs, Journal, MODE_REG_600, 1, Fs->JournalBlocks,
                  Fs->IndexCount);
        MapJournal(Fs, Journal);

        /* a copy of the mapping is kept in the superblock */
        Fs->Super.s_jnl_backup_type = 1;
        memcpy(Fs->Super.s_jnl_blocks, Journal->i_block,
               sizeof(Journal->i_block));
        Fs->Super.s_jnl_blocks[16] = Journal->i_size_lo;
    }

    for (Ino = 1; Fs->Csum && Ino <= LPF_INO; Ino++) {
        INODE *Inode = &Inodes[Ino - 1];
        if (Inode->i_mode == 0) {
            continue;
        }
        crc = Crc32c(InodeSeed(Fs, Ino), Inode, INODE_SIZE);
        Inode->i_checksum_lo = (uint16_t)crc;
        Inode->i_checksum_hi = (uint16_t)(crc >> 16);
    }

    rc = WriteBlocks(Fs, Table, Inodes, Blocks);
    free(Inodes);

    return rc;
}

/*
 * directories
 */

static uint8_t *AddEntry(uint8_t *p, uint32_t Ino, const char *Name,
                         uint32_t RecordLength)
{
    size_t Length = strlen(Name);

    *(uint32_t *)p = Ino;
    *(uint16_t *)(p + 4) = (uint16_t)RecordLength;
    p[6] = (uint8_t)Length;
    p[7] = Ino ? 2 : 0;                 /* a directory */
    memcpy(p + 8, Name, Length);

    return p + RecordLength;
}

static int WriteDirectoryBlock(MKEXT *Fs, uint64_t Block, uint32_t Ino)
{
    if (Fs->Csum) {
        /* the checksum is in a fake directory entry at the end */
        uint8_t *Tail = Fs->Block + Fs->BlockSize - 12;
        *(uint16_t *)(Tail + 4) = 12;
        Tail[7] = 0xDE;
        *(uint32_t *)(Tail + 8) =
            Crc32c(InodeSeed(Fs, Ino), Fs->Block, Fs->BlockSize - 12);
    }
    return WriteBlocks(Fs, Block, Fs->Block, 1);
}

static int WriteDirectories(MKEXT *Fs)
{
    uint32_t i, Size = Fs->BlockSize - (Fs->Csum ? 12 : 0);
    uint8_t *p;
    int rc;

    memset(Fs->Block, 0, Fs->BlockSize);
    p = AddEntry(Fs->Block, ROOT_INO, ".", 12);
    p = AddEntry(p, ROOT_INO, "..", 12);
    AddEntry(p, LPF_INO, "lost+found", Size - 24);
    rc = WriteDirectoryBlock(Fs, Fs->RootBlock, ROOT_INO);

    for (i = 0; i < Fs->LpfBlocks && rc == 0; i++) {
        memset(Fs->Block, 0, Fs->BlockSize);
        if (i == 0) {
            p = AddEntry(Fs->Block, LPF_INO, ".", 12);
            AddEntry(p, ROOT_INO, "..", Size - 12);
        } else {
            AddEntry(Fs->Block, 0, "", Size);
        }
        rc = WriteDirectoryBlock(Fs, Fs->LpfBlock + i, LPF_INO);
    }

    return rc;
}

/*
 * journal
 */

static int WriteJournal(MKEXT *Fs)
{
    uint32_t *Header = (uint32_t *)Fs->Block;
    uint32_t i;
    int rc;

    /* it must not contain parts of an old journal */
    for (i = 0; i < Fs->RunCount; i++) {
        rc = ZeroBlocks(Fs, Fs->Runs[i].Start, Fs->Runs[i].Count);
        if (rc) {
            return rc;
        }
    }

    rc = WriteJournalMap(Fs);
    if (rc) {
        return rc;
    }

    /* the journal is big endian */
    memset(Fs->Block, 0, Fs->BlockSize);
    Header[0] = JBD_MAGIC;
    Header[1] = Swap32(4);                  /* superblock, version 2 */
    Header[3] = Swap32(Fs->BlockSize);
    Header[4] = Swap32(Fs->JournalBlocks);
    Header[5] = Swap32(1);                  /* first block of the log */
    Header[6] = Swap32(1);                  /* first commit id */
    Header[16] = Swap32(1);                 /* number of users */

    return WriteBlocks(Fs, Fs->Runs[0].Start, Fs->Block, 1);
}

/*
 * superblock
 */

static void BuildSuper(MKEXT *Fs)
{
    const MKEXT_PARAMS *P = Fs->P;
    SUPER *s = &Fs->Super;
    uint64_t Reserved = Fs->Blocks / 20;    /* 5% for root, as mke2fs */
    uint64_t Free = 0;
    uint32_t g, Now = (uint32_t)P->Now;
    uint8_t NowHi = (uint8_t)(P->Now >> 32);

    for (g = 0; g < Fs->Groups; g++) {
        Free += GroupBlocks(Fs, g) - GroupUsed(Fs, g);
    }

    s->s_inodes_count = Fs->InodesPerGroup * Fs->Groups;
    s->s_blocks_count_lo = (uint32_t)Fs->Blocks;
    s->s_blocks_count_hi = (uint32_t)(Fs->Blocks >> 32);
    s->s_r_blocks_count_lo = (uint32_t)Reserved;
    s->s_r_blocks_count_hi = (uint32_t)(Reserved >> 32);
    s->s_free_blocks_count_lo = (uint32_t)Free;
    s->s_free_blocks_count_hi = (uint32_t)(Free >> 32);
    s->s_free_inodes_count = s->s_inodes_count - LPF_INO;
    s->s_first_data_block = Fs->FirstBlock;
    s->s_log_block_size = Fs->BlockSize == 1024 ? 0 :
                          Fs->BlockSize == 2048 ? 1 : 2;
    s->s_log_cluster_size = s->s_log_block_size;
    s->s_blocks_per_group = Fs->BlocksPerGroup;
    s->s_clusters_per_group = Fs->BlocksPerGroup;
    s->s_inodes_per_group = Fs->InodesPerGroup;
    s->s_wtime = s->s_lastcheck = s->s_mkfs_time = Now;
    s->s_wtime_hi = s->s_lastcheck_hi = s->s_mkfs_time_hi = NowHi;
    s->s_max_mnt_count = 0xFFFF;
    s->s_magic = 0xEF53;
    s->s_state = 1;                         /* clean */
    s->s_errors = 1;                        /* continue */
    s->s_rev_level = 1;
    s->s_first_ino = LPF_INO;
    s->s_inode_size = INODE_SIZE;
    s->s_min_extra_isize = EXTRA_ISIZE;
    s->s_want_extra_isize = EXTRA_ISIZE;
    s->s_def_hash_version = 1;              /* half md4 */
    s->s_flags = 1;                         /* signed directory hash */
    s->s_default_mount_opts = 0x000C;       /* user_xattr, acl */
    memcpy(s->s_uuid, P->Uuid, 16);
    memcpy(s->s_hash_seed, P->HashSeed, 16);
    memcpy(s->s_volume_name, P->Label, strlen(P->Label));

    s->s_feature_compat = COMPAT_EXT_ATTR | COMPAT_DIR_INDEX;
    s->s_feature_incompat = INCOMPAT_FILETYPE;
    s->s_feature_ro_compat = RO_COMPAT_SPARSE_SUPER | RO_COMPAT_LARGE_FILE;

    if (P->Version >= 3) {
        s->s_feature_compat |= COMPAT_HAS_JOURNAL;
        s->s_journal_inum = JOURNAL_INO;
    }
    if (P->Version == 4) {
        s->s_feature_incompat |= INCOMPAT_EXTENTS | INCOMPAT_64BIT;
        s->s_feature_ro_compat |= RO_COMPAT_HUGE_FILE | RO_COMPAT_DIR_NLINK |
                                  RO_COMPAT_EXTRA_ISIZE |
                                  RO_COMPAT_METADATA_CSUM;
        s->s_desc_size = (uint16_t)Fs->DescSize;
        s->s_checksum_type = 1;             /* crc32c */
    }
}

static int WriteSuper(MKEXT *Fs, uint32_t Group)
{
    uint32_t Offset = 0;
    uint64_t Block = GroupStart(Fs, Group);

    if (Group == 0 && Fs->BlockSize > SB_OFFSET) {
        Offset = SB_OFFSET;
    }

    Fs->Super.s_block_group_nr = (uint16_t)Group;
    if (Fs->Csum) {
        Fs->Super.s_checksum = Crc32c(~0u, &Fs->Super, SB_SIZE - 4);
    }

    memset(Fs->Block, 0, Fs->BlockSize);
    memcpy(Fs->Block + Offset, &Fs->Super, SB_SIZE);

    return WriteBlocks(Fs, Block, Fs->Block, 1);
}

static int WriteGroup(MKEXT *Fs, uint32_t Group)
{
    uint64_t Start = GroupStart(Fs, Group);
    uint64_t Bitmap = Start + GroupBitmap(Fs, Group);
    int rc = 0;

    if (HasSuper(Group)) {
        /* the superblock of group 0 is written last */
        if (Group != 0) {
            rc = WriteSuper(Fs, Group);
        }
        if (rc == 0) {
            rc = WriteBlocks(Fs, Start + 1, Fs->Gdt, Fs->GdtBlocks);
        }
    }
    if (rc == 0) {
        BuildBlockBitmap(Fs, Group);
        rc = WriteBlocks(Fs, Bitmap, Fs->Block, 1);
    }
    if (rc == 0) {
        BuildInodeBitmap(Fs, Group);
        rc = WriteBlocks(Fs, Bitmap + 1, Fs->Block, 1);
    }
    if (rc == 0) {
        rc = ZeroBlocks(Fs, Bitmap + 2, Fs->ItableBlocks);
    }

    return rc;
}

static int WriteAll(MKEXT *Fs)
{
    uint32_t g;
    int rc;

    /*
     * The old filesystem is made unrecognizable first and the new superblock
     * is written last, so an interrupted format never leaves something that
     * looks like a valid filesystem.
     */

    rc = WipeSignatures(Fs);
    if (rc == 0) {
        rc = Fs->P->Flush(Fs->P->Context);
    }
    if (rc == 0 && Fs->P->ZeroAll) {
        rc = ZeroVolume(Fs);
    }
    if (rc == 0 && Fs->JournalBlocks) {
        rc = WriteJournal(Fs);
    }
    if (rc == 0) {
        rc = WriteDirectories(Fs);
    }
    if (rc) {
        return rc;
    }

    BuildDescriptors(Fs);

    for (g = 0; g < Fs->Groups; g++) {
        rc = WriteGroup(Fs, g);
        if (rc == 0 && g == 0) {
            /* also completes Fs->Super, before the first copy is written */
            rc = WriteInodes(Fs);
        }
        if (rc == 0) {
            rc = Progress(Fs, g, Fs->Groups, Fs->P->ZeroAll ? 90 : 0, 100);
        }
        if (rc) {
            return rc;
        }
    }

    rc = Fs->P->Flush(Fs->P->Context);
    if (rc == 0) {
        rc = WriteSuper(Fs, 0);
    }
    if (rc == 0) {
        rc = Fs->P->Flush(Fs->P->Context);
    }

    return rc;
}

int MkExtFormat(const MKEXT_PARAMS *Params)
{
    MKEXT *Fs;
    int rc;

    Fs = (MKEXT *)calloc(1, sizeof(MKEXT));
    if (Fs == NULL) {
        return MKEXT_ERR_MEMORY;
    }
    Fs->P = Params;

    rc = LayoutGroups(Fs);
    if (rc == 0) {
        rc = LayoutData(Fs);
    }
    if (rc == 0) {
        Fs->Gdt = (uint8_t *)calloc(Fs->GdtBlocks, Fs->BlockSize);
        Fs->Block = (uint8_t *)malloc(Fs->BlockSize);
        Fs->Zero = (uint8_t *)calloc(1, IO_SIZE);
        if (Fs->Gdt == NULL || Fs->Block == NULL || Fs->Zero == NULL) {
            rc = MKEXT_ERR_MEMORY;
        }
    }
    if (rc == 0) {
        Fs->Seed = Crc32c(~0u, Params->Uuid, 16);
        BuildSuper(Fs);
        rc = WriteAll(Fs);
    }

    free(Fs->Gdt);
    free(Fs->Block);
    free(Fs->Zero);
    free(Fs);

    return rc;
}
