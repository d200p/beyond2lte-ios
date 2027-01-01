; SPDX-License-Identifier: MIT
; S10 port, round 179: written for this project. Textures and a buffer that are variables of the program and no arguments of the
; function: Metal 4 names them in !air.global_bindings, and a load of the variable is the handle. One is read in another function, one
; is used by nobody. A texel (x, y) of texture t reads (100 + t, x, y, 1).
; RESULT | 467ac800 46ad0200 46dd1000 4706c700 471f3e00 4737ed00 4750d400 454f3000 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS 105 + n of texture 5, plus 109 of texture 9, times word n of the buffer 2 (its low byte)
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%texture = type { ptr addrspace(1) }

@near = internal unnamed_addr addrspace(2) externally_initialized constant %texture undef, align 8
@far = internal unnamed_addr addrspace(2) externally_initialized constant %texture undef, align 8
@nobody = internal unnamed_addr addrspace(2) externally_initialized constant %texture undef, align 8
@scale = internal unnamed_addr addrspace(2) externally_initialized constant ptr addrspace(1) undef, align 8

declare { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x i32>, <2 x i32>, i32, i32)
declare ptr addrspace(2) @air.get_read_sampler()

define internal fastcc float @there(i32 %0) noinline {
  %2 = call ptr addrspace(2) @air.get_read_sampler()
  %3 = load ptr addrspace(1), ptr addrspace(2) @far, align 8
  %4 = insertelement <2 x i32> zeroinitializer, i32 %0, i64 1
  %5 = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %3, ptr addrspace(2) %2, <2 x i32> %4, <2 x i32> zeroinitializer, i32 0, i32 1)
  %6 = extractvalue { <4 x float>, i8 } %5, 0
  %7 = extractelement <4 x float> %6, i64 0
  ret float %7
}

define void @program_scope(ptr addrspace(1) "air-buffer-no-alias" %0) {
  %s = call ptr addrspace(2) @air.get_read_sampler()
  br label %loop

loop:
  %n = phi i32 [ 0, %1 ], [ %more, %loop ]
  %i = zext i32 %n to i64
  %t = load ptr addrspace(1), ptr addrspace(2) @near, align 8
  %at = insertelement <2 x i32> zeroinitializer, i32 %n, i64 0
  %r = call { <4 x float>, i8 } @air.read_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) %s, <2 x i32> %at, <2 x i32> zeroinitializer, i32 0, i32 1)
  %r4 = extractvalue { <4 x float>, i8 } %r, 0
  %rx = extractelement <4 x float> %r4, i64 0
  %ry = extractelement <4 x float> %r4, i64 1
  %a = fadd float %rx, %ry
  %b = call fastcc float @there(i32 %n)
  %c = fadd float %a, %b
  %p = load ptr addrspace(1), ptr addrspace(2) @scale, align 8
  %q = getelementptr inbounds i32, ptr addrspace(1) %p, i64 %i
  %w = load i32, ptr addrspace(1) %q, align 4
  %byte = and i32 %w, 255
  %f = uitofp i32 %byte to float
  %v = fmul float %c, %f
  %to = getelementptr inbounds float, ptr addrspace(1) %0, i64 %i
  store float %v, ptr addrspace(1) %to, align 4
  %more = add i32 %n, 1
  %end = icmp eq i32 %more, 8
  br i1 %end, label %out, label %loop

out:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!air.global_bindings = !{!6, !8, !10, !12}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @program_scope, !3, !4}
!3 = !{}
!4 = !{!5}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{!"air.global_binding", ptr addrspace(2) @near, !7}
!7 = !{i32 -1, !"air.texture", !"air.location_index", i32 5, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"near"}
!8 = !{!"air.global_binding", ptr addrspace(2) @nobody, !9}
!9 = !{i32 -1, !"air.texture", !"air.location_index", i32 6, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"nobody"}
!10 = !{!"air.global_binding", ptr addrspace(2) @far, !11}
!11 = !{i32 -1, !"air.texture", !"air.location_index", i32 9, i32 1, !"air.read", !"air.arg_type_name", !"texture2d<float, read>", !"air.arg_name", !"far"}
!12 = !{!"air.global_binding", ptr addrspace(2) @scale, !13}
!13 = !{i32 -1, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"scale"}
