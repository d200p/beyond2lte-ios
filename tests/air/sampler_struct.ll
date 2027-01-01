; SPDX-License-Identifier: MIT
; S10 port, round 180: written for this project, in the shape Metal gives a filter of Core Image: one function puts a texture, its sampler,
; the pointer to its numbers and the place into a struct, which the filter's function is handed in pieces, a texture and a sampler in a
; struct of one each. The pointers were lost on the way ("argument 0 is not a texture"). Two such structs, whose numbers move with the
; loop or lie at one of two places. The run gives texture t at (x, y) as (100 + t, x, y, 1).
; RESULT | 4aa16dca 4a9ffe9a 4aa2776a 4aa1083a 4aa3810a 4aa211da 4aa48aaa 4aa31b7a | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS 101 + 1000 x + 100000 * 3 of the first and 16 times 100 + 1000 x + 100000 * 3 of the second: x is n + the last four bits of word
; EXPECTS 4n of b1, and n + those of word 8 of b2, or 9 for an odd n
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%texture = type { ptr addrspace(1) }
%sampler = type { ptr addrspace(2) }
%source = type { %texture, %sampler, ptr addrspace(1), <2 x float> }

declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare float @air.convert.f.f32.u.i32(i32)

define internal fastcc %source @make(ptr addrspace(1) %0, ptr addrspace(2) %1, ptr addrspace(1) %2, <2 x float> %3) noinline {
  %5 = insertvalue %source poison, ptr addrspace(1) %0, 0, 0
  %6 = insertvalue %source %5, ptr addrspace(2) %1, 1, 0
  %7 = insertvalue %source %6, ptr addrspace(1) %2, 2
  %8 = insertvalue %source %7, <2 x float> %3, 3
  ret %source %8
}

define %source @builder(ptr addrspace(1) %0, ptr addrspace(2) %1, ptr addrspace(1) %2, <2 x float> %3) noinline {
  %5 = tail call fastcc %source @make(ptr addrspace(1) %0, ptr addrspace(2) %1, ptr addrspace(1) %2, <2 x float> %3)
  %6 = extractvalue %source %5, 0
  %7 = extractvalue %texture %6, 0
  %8 = extractvalue %source %5, 1
  %9 = extractvalue %sampler %8, 0
  %10 = extractvalue %source %5, 2
  %11 = extractvalue %source %5, 3
  %12 = insertvalue %source poison, ptr addrspace(1) %7, 0, 0
  %13 = insertvalue %source %12, ptr addrspace(2) %9, 1, 0
  %14 = insertvalue %source %13, ptr addrspace(1) %10, 2
  %15 = insertvalue %source %14, <2 x float> %11, 3
  ret %source %15
}

define internal %source @either(ptr addrspace(1) %0, ptr addrspace(2) %1, ptr addrspace(1) %2, <2 x float> %3, i1 %4) noinline {
  br i1 %4, label %6, label %8

6:
  %7 = call %source @builder(ptr addrspace(1) %0, ptr addrspace(2) %1, ptr addrspace(1) %2, <2 x float> %3)
  ret %source %7

8:
  %9 = getelementptr inbounds i32, ptr addrspace(1) %2, i64 1
  %10 = call %source @builder(ptr addrspace(1) %0, ptr addrspace(2) %1, ptr addrspace(1) %9, <2 x float> %3)
  ret %source %10
}

define <4 x float> @filter(%texture %0, %sampler %1, ptr addrspace(1) %2, <2 x float> %3) noinline {
  %5 = load i32, ptr addrspace(1) %2, align 4
  %6 = and i32 %5, 15
  %7 = tail call float @air.convert.f.f32.u.i32(i32 %6)
  %8 = extractelement <2 x float> %3, i64 0
  %9 = fadd float %7, %8
  %10 = insertelement <2 x float> %3, float %9, i64 0
  %11 = extractvalue %texture %0, 0
  %12 = extractvalue %sampler %1, 0
  %13 = tail call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %11, ptr addrspace(2) %12, <2 x float> %10, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %14 = extractvalue { <4 x float>, i8 } %13, 0
  ret <4 x float> %14
}

define internal float @sum(<4 x float> %0) {
  %2 = extractelement <4 x float> %0, i64 0
  %3 = extractelement <4 x float> %0, i64 1
  %4 = extractelement <4 x float> %0, i64 2
  %5 = fmul float %3, 1.000000e+03
  %6 = fmul float %4, 1.000000e+05
  %7 = fadd float %2, %5
  %8 = fadd float %7, %6
  ret float %8
}

define void @sampler_struct(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1, ptr addrspace(1) "air-buffer-no-alias" %2, ptr addrspace(1) %3, ptr addrspace(1) %4, ptr addrspace(2) %5, ptr addrspace(2) %6) {
  %b8 = getelementptr inbounds i32, ptr addrspace(1) %2, i64 8
  br label %loop

loop:
  %n = phi i64 [ 0, %7 ], [ %more, %loop ]
  %i = trunc i64 %n to i32
  %x = call float @air.convert.f.f32.u.i32(i32 %i)
  %dc = insertelement <2 x float> <float undef, float 3.000000e+00>, float %x, i64 0
  %at = shl i64 %n, 2
  %numbers = getelementptr inbounds i32, ptr addrspace(1) %1, i64 %at
  %a = call %source @builder(ptr addrspace(1) %4, ptr addrspace(2) %5, ptr addrspace(1) %numbers, <2 x float> %dc)
  %a0 = extractvalue %source %a, 0
  %a1 = extractvalue %source %a, 1
  %a2 = extractvalue %source %a, 2
  %a3 = extractvalue %source %a, 3
  %first = call <4 x float> @filter(%texture %a0, %sampler %a1, ptr addrspace(1) %a2, <2 x float> %a3)
  %bit = and i32 %i, 1
  %even = icmp eq i32 %bit, 0
  %b = call %source @either(ptr addrspace(1) %3, ptr addrspace(2) %6, ptr addrspace(1) %b8, <2 x float> %dc, i1 %even)
  %b0 = extractvalue %source %b, 0
  %b1 = extractvalue %source %b, 1
  %b2 = extractvalue %source %b, 2
  %b3 = extractvalue %source %b, 3
  %second = call <4 x float> @filter(%texture %b0, %sampler %b1, ptr addrspace(1) %b2, <2 x float> %b3)
  %s = call float @sum(<4 x float> %first)
  %t = call float @sum(<4 x float> %second)
  %u = fmul float %t, 1.600000e+01
  %r = fadd float %s, %u
  %to = getelementptr inbounds float, ptr addrspace(1) %0, i64 %n
  store float %r, ptr addrspace(1) %to, align 4
  %more = add i64 %n, 1
  %end = icmp eq i64 %more, 8
  br i1 %end, label %out, label %loop

out:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @sampler_struct, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8, !9, !10, !11}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b2"}
!8 = !{i32 3, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"t0"}
!9 = !{i32 4, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"t1"}
!10 = !{i32 5, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s0"}
!11 = !{i32 6, !"air.sampler", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s1"}
