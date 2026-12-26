; SPDX-License-Identifier: MIT
; S10 port, round 159: written for this project (no shader of Apple's is in it). The function calls.ll is linked with: a
; module of its own, with a table of its own.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

@table = internal unnamed_addr addrspace(2) constant [2 x i32] [i32 100, i32 200], align 4

define i32 @effect_v1(i32 %0, ptr addrspace(2) %1) {
  %3 = mul i32 %0, 3
  %4 = load i32, ptr addrspace(2) %1, align 4
  %5 = add i32 %3, %4
  %6 = load i32, ptr addrspace(2) getelementptr inbounds ([2 x i32], ptr addrspace(2) @table, i64 0, i64 1), align 4
  %7 = add i32 %5, %6
  ret i32 %7
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.visible = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @effect_v1, !3, !5}
!3 = !{!4}
!4 = !{!"air.visible_output", !"air.arg_type_name", !"uint"}
!5 = !{!6, !7}
!6 = !{i32 0, !"air.visible_input", !"air.arg_type_name", !"uint", !"air.arg_name", !"a"}
!7 = !{i32 1, !"air.visible_input", !"air.arg_type_name", !"uint", !"air.arg_name", !"numbers"}
