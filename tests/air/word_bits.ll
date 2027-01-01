; SPDX-License-Identifier: MIT
; S10 port, round 179: written for this project. A word's bits turned round, its bytes, how many are set, and two words moved as one.
; RESULT | ffafad30 b2efb20b 50928e89 6dc51c1c ae40728b 7f77b7c2 69594cc3 29b6be34 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS of word w of b1, one after the other: w turned round, its bytes turned round, its bits counted, w and the next word moved by w & 31
; EXPECTS (by 0 too), the low half's bytes turned round and its bits counted, a byte and the next moved by 3, and w moved round by 16
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

declare i32 @llvm.bitreverse.i32(i32)
declare i32 @llvm.bswap.i32(i32)
declare i16 @llvm.bswap.i16(i16)
declare i32 @llvm.ctpop.i32(i32)
declare i16 @llvm.ctpop.i16(i16)
declare i32 @llvm.fshl.i32(i32, i32, i32)
declare i32 @llvm.fshr.i32(i32, i32, i32)
declare i8 @llvm.fshl.i8(i8, i8, i8)

define void @word_bits(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1) {
  br label %loop

loop:
  %n = phi i64 [ 0, %2 ], [ %more, %loop ]
  %sum = phi i32 [ 0, %2 ], [ %all, %loop ]
  %from = getelementptr inbounds i32, ptr addrspace(1) %1, i64 %n
  %w = load i32, ptr addrspace(1) %from, align 4
  %after = getelementptr inbounds i32, ptr addrspace(1) %from, i64 1
  %v = load i32, ptr addrspace(1) %after, align 4
  %a = call i32 @llvm.bitreverse.i32(i32 %w)
  %b = call i32 @llvm.bswap.i32(i32 %w)
  %c = call i32 @llvm.ctpop.i32(i32 %w)
  %by = lshr i32 %w, 4
  %d = call i32 @llvm.fshl.i32(i32 %w, i32 %v, i32 %by)
  %d0 = call i32 @llvm.fshl.i32(i32 %w, i32 %v, i32 0)
  %d1 = call i32 @llvm.fshr.i32(i32 %w, i32 %v, i32 %by)
  %d2 = call i32 @llvm.fshr.i32(i32 %w, i32 %v, i32 32)
  %h = trunc i32 %w to i16
  %e = call i16 @llvm.bswap.i16(i16 %h)
  %e32 = zext i16 %e to i32
  %f = call i16 @llvm.ctpop.i16(i16 %h)
  %f32 = zext i16 %f to i32
  %l = trunc i32 %w to i8
  %m = trunc i32 %v to i8
  %g = call i8 @llvm.fshl.i8(i8 %l, i8 %m, i8 3)
  %g32 = zext i8 %g to i32
  %r = call i32 @llvm.fshl.i32(i32 %w, i32 %w, i32 16)
  %s1 = xor i32 %a, %sum
  %s2 = mul i32 %s1, 31
  %s3 = xor i32 %s2, %b
  %s4 = mul i32 %s3, 31
  %s5 = add i32 %s4, %c
  %s6 = xor i32 %s5, %d
  %s7 = mul i32 %s6, 31
  %s8 = add i32 %s7, %d0
  %s9 = xor i32 %s8, %d1
  %t1 = mul i32 %s9, 31
  %t2 = add i32 %t1, %d2
  %t3 = xor i32 %t2, %e32
  %t4 = mul i32 %t3, 31
  %t5 = add i32 %t4, %f32
  %t6 = mul i32 %t5, 31
  %t7 = xor i32 %t6, %g32
  %all = add i32 %t7, %r
  %to = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %n
  store i32 %all, ptr addrspace(1) %to, align 4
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
!2 = !{ptr @word_bits, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
