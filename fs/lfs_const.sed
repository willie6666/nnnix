# Build step, not a patch: littlefs reads its geometry, buffers and block
# device through lfs->cfg at every use. nnnix has one fixed configuration, so
# the build compiles a copy of lfs.c that takes them as constants
# (LFS_CFG_* in fs/lfs_port.h): divisions become shifts and the device calls
# are direct. Only the block count stays in lfs->cfg: it depends on the flash.
s/lfs->cfg->(read|prog|erase|sync)\(lfs->cfg/LFS_CFG_\1(0/g
s/lfs->cfg->([a-z]+_(size|cycles|max|thresh|buffer))/LFS_CFG_\1/g
s/file->cfg->attr_count/LFS_FILE_ATTRS/g
