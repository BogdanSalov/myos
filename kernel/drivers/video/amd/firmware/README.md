# AMD microcode files

Obtain uncompressed AMD firmware from a trusted linux-firmware distribution under its applicable license. Place `renoir_sdma.bin` in `blobs/amdgpu/` under this directory; the image build copies .bin files to `/config/firmware/amdgpu/`. No firmware binaries are supplied here. The driver currently validates/stages firmware but does not upload it.

For Lucienne GFX9.3, add `renoir_pfp.bin`, `renoir_me.bin`,
`renoir_ce.bin`, `renoir_mec.bin`, `renoir_rlc.bin`. The MEC jump table
and supported RLC save/restore firmware are extracted into separate BOs.
`amdgpu_prepare=1 amdgpu_hw=gfx-load` stages these and attempts PSP
LOAD_IP_FW only after verified TMR setup. No CP queue is started yet.
