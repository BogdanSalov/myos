
/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */
#ifndef FAT12_MOUNT_H
#define FAT12_MOUNT_H

typedef struct fat_mount_info {
    /* FS type
     * 0 = FAT12
     * 1 = FAT16
     * 2 = FAT32
     * 3 = EXFAT
     */
    int type;
    uint32_t n_sectors;
    uint32_t fat_offset;
    uint32_t n_root_entries;
    uint32_t root_offset;
    uint32_t root_size;
    uint32_t fat_size;
    uint32_t fat_entry_size;
    uint32_t first_data_sector;
    uint32_t data_sectors;
    uint32_t cluster_sectors;
    uint32_t part_offset;       // first sector of the FAT partition (0 without partition table)
    uint32_t volume_id;         // serial number of the volume
    uint32_t n_fats;
    uint32_t root_cluster;      // FAT32: first cluster of the root directory
    uint32_t total_clusters;    // valid clusters: 2 .. total_clusters + 1
    uint32_t next_free;         // where to start looking for a free cluster
    uint32_t fsinfo_sector;     // FAT32 FSInfo sector (0 = none)
    uint32_t free_count;        // FAT32 free clusters from FSInfo (0xFFFFFFFF = unknown)
    uint32_t fsinfo_dirty;      // FSInfo must be written
} fat_mount_info_t;

#endif

