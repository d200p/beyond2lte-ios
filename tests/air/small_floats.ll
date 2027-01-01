; SPDX-License-Identifier: MIT
; S10 port, round 179: written for this project. Two pixel formats of 32 bits taken apart: RGB9E5Float, three numbers with one power of two,
; and RG11B10Float, three small floats. And what a kernel asks by a call: its place, its groups, its quad, which for the run's one thread
; of a threadgroup of 8 x 8 x 8 are all 0 or that.
; RESULT | 3d240000 3d138000 3d2a8000 46900000 3d920000 3dd40000 00000048 000103a5 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS the three numbers of each of two formats from word 1 of b1, the group's height times 8 and its 8 lanes (72), and
; EXPECTS 0xa5 | 3 << 8 (the third of three halves) | 1 << 16 (the one thread of the quad)
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

declare <3 x float> @air.unpack.unorm.rgb9e5.v3f32(i32)
declare <3 x float> @air.unpack.unorm.rg11b10f.v3f32(i32)
declare i32 @air.get_local_size.i32(i32)
declare i16 @air.get_local_id.i16(i16)
declare i32 @air.get_simdgroup_size.i32()
declare i32 @air.quad_sum.s.i32(i32)
declare i8 @air.simd_or.u.i8(i8)
declare <3 x half> @air.quad_sum.v3f16(<3 x half>)
declare i16 @air.quad_active_threads_mask()

define void @small_floats(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1) {
  %from = getelementptr inbounds i32, ptr addrspace(1) %1, i64 1
  %w = load i32, ptr addrspace(1) %from, align 4
  %a = call <3 x float> @air.unpack.unorm.rgb9e5.v3f32(i32 %w)
  %b = call <3 x float> @air.unpack.unorm.rg11b10f.v3f32(i32 %w)
  %a0 = extractelement <3 x float> %a, i64 0
  %a1 = extractelement <3 x float> %a, i64 1
  %a2 = extractelement <3 x float> %a, i64 2
  %b0 = extractelement <3 x float> %b, i64 0
  %b1 = extractelement <3 x float> %b, i64 1
  %b2 = extractelement <3 x float> %b, i64 2
  %p1 = getelementptr inbounds float, ptr addrspace(1) %0, i64 1
  %p2 = getelementptr inbounds float, ptr addrspace(1) %0, i64 2
  %p3 = getelementptr inbounds float, ptr addrspace(1) %0, i64 3
  %p4 = getelementptr inbounds float, ptr addrspace(1) %0, i64 4
  %p5 = getelementptr inbounds float, ptr addrspace(1) %0, i64 5
  %p6 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 6
  %p7 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 7
  store float %a0, ptr addrspace(1) %0, align 4
  store float %a1, ptr addrspace(1) %p1, align 4
  store float %a2, ptr addrspace(1) %p2, align 4
  store float %b0, ptr addrspace(1) %p3, align 4
  store float %b1, ptr addrspace(1) %p4, align 4
  store float %b2, ptr addrspace(1) %p5, align 4
  %size = call i32 @air.get_local_size.i32(i32 1)
  %id = call i16 @air.get_local_id.i16(i16 2)
  %lanes = call i32 @air.get_simdgroup_size.i32()
  %id32 = zext i16 %id to i32
  %u = shl i32 %size, 3
  %u1 = add i32 %u, %id32
  %u2 = add i32 %u1, %lanes
  %u3 = call i32 @air.quad_sum.s.i32(i32 %u2)
  store i32 %u3, ptr addrspace(1) %p6, align 4
  %or = call i8 @air.simd_or.u.i8(i8 -91)
  %or32 = zext i8 %or to i32
  %h = call <3 x half> @air.quad_sum.v3f16(<3 x half> <half 0xH3C00, half 0xH4000, half 0xH4200>)
  %h2 = extractelement <3 x half> %h, i64 2
  %h3 = fptoui half %h2 to i32
  %mask = call i16 @air.quad_active_threads_mask()
  %mask32 = zext i16 %mask to i32
  %h4 = mul i32 %h3, 256
  %h5 = mul i32 %mask32, 65536
  %o1 = add i32 %or32, %h4
  %o2 = add i32 %o1, %h5
  store i32 %o2, ptr addrspace(1) %p7, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @small_floats, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
