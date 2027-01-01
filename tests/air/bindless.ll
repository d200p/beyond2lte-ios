; SPDX-License-Identifier: MIT
; S10 port, round 179: written for this project. A set of two arrays of 16,384 descriptors, one of buffers and one of textures, of
; which the instance's own constants choose: what Maps' Flyover draws a city with (air_pick.c). The run has instance 2, and nobody
; who binds: each chosen descriptor is the number it got in the shader, buffer 3 and texture 0.
; RESULT | b7b0a9a2 42c80000 42ca0000 766f6861 928b847d 3f800000 cac3bcb5 e6dfd8d1 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS a word of the chosen buffer, a texel of the chosen texture, the same texture for the same number, and a number of the set
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%set = type { [16384 x ptr addrspace(1)], [16384 x ptr addrspace(1)] }
%mesh = type { [3 x i32], i32, i32 }

@__air_sampler_state = internal addrspace(2) constant [2 x i64] [i64 34901797601017929, i64 0], align 8

declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x i32>, <2 x i32>, i32, i32)

define void @bindless(i32 %0, ptr addrspace(1) "air-buffer-no-alias" %1, ptr addrspace(2) %2, ptr addrspace(2) %3) {
  %i = zext i32 %0 to i64
  %a = getelementptr inbounds %mesh, ptr addrspace(2) %3, i64 %i, i32 1
  %b = getelementptr inbounds %mesh, ptr addrspace(2) %3, i64 %i, i32 2
  %x = load i32, ptr addrspace(2) %a, align 4
  %y = load i32, ptr addrspace(2) %b, align 4
  %xl = zext i32 %x to i64
  %yl = zext i32 %y to i64
  %p = getelementptr inbounds %set, ptr addrspace(2) %2, i64 0, i32 0, i64 %xl
  %d = load ptr addrspace(1), ptr addrspace(2) %p, align 8
  %e = getelementptr inbounds i32, ptr addrspace(1) %d, i64 %i
  %w = load i32, ptr addrspace(1) %e, align 4
  store i32 %w, ptr addrspace(1) %1, align 4
  %q = getelementptr inbounds %set, ptr addrspace(2) %2, i64 0, i32 1, i64 %yl
  %n = load i64, ptr addrspace(2) %q, align 8
  %t = inttoptr i64 %n to ptr addrspace(1)
  %r = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) @__air_sampler_state, <2 x i32> zeroinitializer, <2 x i32> zeroinitializer, i32 0, i32 1)
  %r0 = extractvalue { <4 x float>, i8 } %r, 0
  %r1 = extractelement <4 x float> %r0, i64 0
  %to1 = getelementptr inbounds float, ptr addrspace(1) %1, i64 1
  store float %r1, ptr addrspace(1) %to1, align 4
  ; its neighbour in the array is another texture
  %y1 = add nuw nsw i64 %yl, 1
  %q2 = getelementptr inbounds %set, ptr addrspace(2) %2, i64 0, i32 1, i64 %y1
  %n2 = load i64, ptr addrspace(2) %q2, align 8
  %t2 = inttoptr i64 %n2 to ptr addrspace(1)
  %s = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t2, ptr addrspace(2) @__air_sampler_state, <2 x i32> zeroinitializer, <2 x i32> zeroinitializer, i32 0, i32 1)
  %s0 = extractvalue { <4 x float>, i8 } %s, 0
  %s1 = extractelement <4 x float> %s0, i64 0
  %to2 = getelementptr inbounds float, ptr addrspace(1) %1, i64 2
  store float %s1, ptr addrspace(1) %to2, align 4
  ; and the same again is the same one
  %n3 = load i64, ptr addrspace(2) %q, align 8
  %t3 = inttoptr i64 %n3 to ptr addrspace(1)
  %u = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t3, ptr addrspace(2) @__air_sampler_state, <2 x i32> <i32 1, i32 1>, <2 x i32> zeroinitializer, i32 0, i32 1)
  %u0 = extractvalue { <4 x float>, i8 } %u, 0
  %u1 = extractelement <4 x float> %u0, i64 0
  %u2 = fsub float %u1, %r1
  %u3 = fadd float %u2, 1.000000e+00
  %to3 = getelementptr inbounds float, ptr addrspace(1) %1, i64 5
  store float %u3, ptr addrspace(1) %to3, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.vertex = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @bindless, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8}
!5 = !{i32 0, !"air.instance_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"iid"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.indirect_buffer", !"air.buffer_size", i32 262144, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !9, !"air.arg_type_size", i32 262144, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"Set", !"air.arg_name", !"set"}
!8 = !{i32 3, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 20, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"Mesh", !"air.arg_name", !"meshes"}
!9 = !{!"air.struct_type_info", !12, i32 0, i32 131072, i32 0, !"metal::array", !"buffers", !"air.indirect_argument", i32 0, i32 131072, i32 131072, i32 0, !"array<texture2d<float, read>, 16384>", !"textures", !"air.indirect_argument", !11}
!10 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 16384, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"__elems"}
!11 = !{i32 1, !"air.texture", !"air.location_index", i32 16384, i32 16384, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"textures"}
!12 = !{i32 0, i32 8, i32 16384, !"uint", !"__elems", !"air.indirect_argument", !10}
