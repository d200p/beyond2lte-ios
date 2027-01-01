; SPDX-License-Identifier: MIT
; S10 port, round 179: written for this project. A texture written at a level only the shader knows, read again there and at the level
; after; how wide that level is; and a line of texels, whose read has no offset before the level. The run keeps what is written to an
; image unit; where nothing was written a texel (x, y) of unit u reads (200 + u, x, y, 1), and one of texture t (100 + t, x, y, 1 + level).
; RESULT | 467d3400 47d35880 48476d40 48939120 48cb3b20 48f827a0 49138410 492b7150 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS for n from 0: 3n, as written to level n & 3 and read there, plus 200 + the unit of the next level (the units of texture 0's
; EXPECTS levels begin after the last image), plus the level's width, 16 >> level, in 1000, plus the line's texel n in 100000 and its level
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32, i32)
declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x i32>, <2 x i32>, i32, i32)
declare { <4 x float>, i8 } @air.read_texture_1d.v4f32(ptr addrspace(1), ptr addrspace(2), i32, i32, i32)
declare i32 @air.get_width_texture_2d(ptr addrspace(1), i32)
declare ptr addrspace(2) @air.get_read_sampler()

define void @image_level(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) %1, ptr addrspace(1) %2) {
  %s = call ptr addrspace(2) @air.get_read_sampler()
  br label %loop

loop:
  %n = phi i32 [ 0, %3 ], [ %more, %loop ]
  %level = and i32 %n, 3
  %next = add i32 %level, 1
  %at = insertelement <2 x i32> <i32 undef, i32 4>, i32 %n, i64 0
  %f = uitofp i32 %n to float
  %f3 = fmul float %f, 3.000000e+00
  %texel = insertelement <4 x float> <float undef, float 9.000000e+00, float 8.000000e+00, float 7.000000e+00>, float %f3, i64 0
  call void @air.write_texture_2d.v4f32(ptr addrspace(1) %1, <2 x i32> %at, <4 x float> %texel, i32 %level, i32 3)
  %r = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %1, ptr addrspace(2) %s, <2 x i32> %at, <2 x i32> zeroinitializer, i32 %level, i32 3)
  %r4 = extractvalue { <4 x float>, i8 } %r, 0
  %rx = extractelement <4 x float> %r4, i64 0
  %elsewhere = insertelement <2 x i32> <i32 undef, i32 5>, i32 %n, i64 0
  %q = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %1, ptr addrspace(2) %s, <2 x i32> %elsewhere, <2 x i32> zeroinitializer, i32 %next, i32 3)
  %q4 = extractvalue { <4 x float>, i8 } %q, 0
  %qx = extractelement <4 x float> %q4, i64 0
  %wide = call i32 @air.get_width_texture_2d(ptr addrspace(1) %1, i32 %level)
  %wf = uitofp i32 %wide to float
  %w3 = fmul float %wf, 1.000000e+03
  %l = call { <4 x float>, i8 } @air.read_texture_1d.v4f32(ptr addrspace(1) %2, ptr addrspace(2) %s, i32 %n, i32 0, i32 1)
  %l4 = extractvalue { <4 x float>, i8 } %l, 0
  %lx = extractelement <4 x float> %l4, i64 1
  %l5 = fmul float %lx, 1.000000e+05
  %ll = extractelement <4 x float> %l4, i64 3
  %a = fadd float %rx, %qx
  %b = fadd float %a, %w3
  %c = fadd float %b, %l5
  %d = fadd float %c, %ll
  %i = zext i32 %n to i64
  %to = getelementptr inbounds float, ptr addrspace(1) %0, i64 %i
  store float %d, ptr addrspace(1) %to, align 4
  %more = add i32 %n, 1
  %end = icmp eq i32 %more, 8
  br i1 %end, label %out, label %loop

out:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @image_level, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.arg_type_name", !"texture2d<float, read_write>", !"air.arg_name", !"t0"}
!7 = !{i32 2, !"air.texture", !"air.location_index", i32 3, i32 1, !"air.read", !"air.arg_type_name", !"texture1d<float, read>", !"air.arg_name", !"line"}
