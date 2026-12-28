# AMD microcode files

Obtain uncompressed AMD firmware from a trusted linux-firmware distribution under its applicable license. Place `renoir_sdma.bin` in `blobs/amdgpu/` under this directory; the image build copies .bin files to `/config/firmware/amdgpu/`. No firmware binaries are supplied here. The driver currently validates/stages firmware but does not upload it.
