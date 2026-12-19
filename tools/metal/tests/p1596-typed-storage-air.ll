; SPDX-License-Identifier: MIT
; Minimal local AIR fixture, assembled with llvm-as. The second entry changes only the Metal slot.
target datalayout = "e-p:64:64:64-i64:64-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @store0(i8 addrspace(1)* %t) {
  call void @air.write_texture_2d.v4f32(i8 addrspace(1)* %t, <2 x i32> <i32 1, i32 1>, <4 x float> <float 5.000000e-01, float 0.0, float 0.0, float 0.0>, i32 0, i32 2)
  ret void
}

define void @store1(i8 addrspace(1)* %t) {
  call void @air.write_texture_2d.v4f32(i8 addrspace(1)* %t, <2 x i32> <i32 1, i32 1>, <4 x float> <float 5.000000e-01, float 0.0, float 0.0, float 0.0>, i32 0, i32 2)
  ret void
}

define void @rw0(i8 addrspace(1)* %t) {
  %s = call i8 addrspace(2)* @air.get_read_sampler()
  %r = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(i8 addrspace(1)* %t, i8 addrspace(2)* %s, <2 x i32> <i32 1, i32 1>, <2 x i32> zeroinitializer, i32 0, i32 3)
  %v = extractvalue { <4 x float>, i8 } %r, 0
  call void @air.write_texture_2d.v4f32(i8 addrspace(1)* %t, <2 x i32> <i32 1, i32 1>, <4 x float> %v, i32 0, i32 3)
  ret void
}

declare i8 addrspace(2)* @air.get_read_sampler()
declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(i8 addrspace(1)*, i8 addrspace(2)*, <2 x i32>, <2 x i32>, i32, i32)
declare void @air.write_texture_2d.v4f32(i8 addrspace(1)*, <2 x i32>, <4 x float>, i32, i32)

!air.kernel = !{!0, !4, !7}
!0 = !{void (i8 addrspace(1)*)* @store0, !1, !2}
!1 = !{}
!2 = !{!3}
!3 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"t"}
!4 = !{void (i8 addrspace(1)*)* @store1, !1, !5}
!5 = !{!6}
!6 = !{i32 0, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<float, write>", !"air.arg_name", !"t"}
!7 = !{void (i8 addrspace(1)*)* @rw0, !1, !8}
!8 = !{!9}
!9 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<float, read_write>", !"air.arg_name", !"t"}
