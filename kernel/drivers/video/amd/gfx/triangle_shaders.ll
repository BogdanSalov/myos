; LLVM 19, target gfx90c, PAL graphics ABI, no scratch or memory loads.
target triple = "amdgcn-amd-amdpal"
declare void @llvm.amdgcn.exp.f32(i32 immarg, i32 immarg, float, float, float, float, i1 immarg, i1 immarg)
define amdgpu_vs void @vs(i32 %id) {
 %a = icmp eq i32 %id, 0
 %b = icmp eq i32 %id, 1
 %x1 = select i1 %b, float 7.500000e-01, float 0.000000e+00
 %x = select i1 %a, float -7.500000e-01, float %x1
 %bottom = icmp ult i32 %id, 2
 %y = select i1 %bottom, float -7.500000e-01, float 7.500000e-01
 call void @llvm.amdgcn.exp.f32(i32 12,i32 15,float %x,float %y,float 0.000000e+00,float 1.000000e+00,i1 true,i1 false)
 ret void
}
define amdgpu_ps void @ps() {
 call void @llvm.amdgcn.exp.f32(i32 0,i32 15,float 1.000000e+00,float 0.000000e+00,float 0.000000e+00,float 1.000000e+00,i1 true,i1 true)
 ret void
}
