; SPDX-License-Identifier: MIT
; S10 port, round 177: written for this project. One of two textures chosen while the shader runs, kept in a local, read in a function
; and beside it. The run gives a texel of texture t at (x, y) as (100 + t, x, y, 1).
; RESULT | 43490000 434a8000 434a0000 434b8000 434b0000 434c8000 434d0000 434f8000 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS (100 + t) + x / 2 + (100 + the other): t is 1 for an even x and 2 for an odd one, the other 0 below six and t from there
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%set = type { [2 x ptr addrspace(1)], i32 }

@__air_sampler_state = internal addrspace(2) constant [2 x i64] [i64 34901797601017929, i64 0], align 8

declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x i32>, <2 x i32>, i32, i32)

define internal fastcc float @reads(ptr %0, i32 %1) noinline {
  %3 = getelementptr inbounds %set, ptr %0, i64 0, i32 0, i64 1
  %4 = load ptr addrspace(1), ptr %3, align 8
  %5 = insertelement <2 x i32> <i32 undef, i32 4>, i32 %1, i64 0
  %6 = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %4, ptr addrspace(2) @__air_sampler_state, <2 x i32> %5, <2 x i32> zeroinitializer, i32 0, i32 1)
  %7 = extractvalue { <4 x float>, i8 } %6, 0
  %8 = extractelement <4 x float> %7, i64 0
  %9 = extractelement <4 x float> %7, i64 1
  %10 = fmul float %9, 5.000000e-01
  %11 = fadd float %8, %10
  ret float %11
}

define void @chosen_texture(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) %1, ptr addrspace(1) %2, ptr addrspace(1) %3) {
  %a = alloca %set, align 8
  %a0 = getelementptr inbounds %set, ptr %a, i64 0, i32 0, i64 0
  store ptr addrspace(1) %1, ptr %a0, align 8
  %a1 = getelementptr inbounds %set, ptr %a, i64 0, i32 0, i64 1
  br label %loop

loop:
  %n = phi i32 [ 0, %4 ], [ %more, %loop ]
  %odd = and i32 %n, 1
  %is = icmp eq i32 %odd, 0
  %t = select i1 %is, ptr addrspace(1) %2, ptr addrspace(1) %3
  store ptr addrspace(1) %t, ptr %a1, align 8
  %small = icmp ult i32 %n, 6
  %r = call fastcc float @reads(ptr %a, i32 %n)
  %first = load ptr addrspace(1), ptr %a0, align 8
  %u = select i1 %small, ptr addrspace(1) %first, ptr addrspace(1) %t
  %x = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %u, ptr addrspace(2) @__air_sampler_state, <2 x i32> zeroinitializer, <2 x i32> zeroinitializer, i32 0, i32 1)
  %y = extractvalue { <4 x float>, i8 } %x, 0
  %z = extractelement <4 x float> %y, i64 0
  %sum = fadd float %r, %z
  %i = zext i32 %n to i64
  %to = getelementptr inbounds float, ptr addrspace(1) %0, i64 %i
  store float %sum, ptr addrspace(1) %to, align 4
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
!2 = !{ptr @chosen_texture, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"t0"}
!7 = !{i32 2, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"t1"}
!8 = !{i32 3, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"t2"}
