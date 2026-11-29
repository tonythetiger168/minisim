#!/usr/bin/env python3
"""svegen.py SEED BLOCKS INSNS > body.S - random SVE / SVE2 instruction
blocks (128-bit vectors) in gen.py's format. Templates: {z} {p} {pl}
(p0-p7) {x} {w} {i:a:b} {c:a,b,..}; '@n' after a slot names its value and
{=n} repeats it. Loads and stores use x28 (a scratch buffer, set by mk.py)
with x26 as a small index. LDNF1 and LDFF1 are left to tests/vplat/a64/sve.c:
the reference used (QEMU 8.2 user mode) loads zeros when the first active
element is not in the first few, though nothing faults."""
import os, random, re, sys
seed, nblocks, ninsn = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])
R = random.Random(seed * 31 + 7)
T = 'b,h,s,d'
TEMPLATES = r'''
rdvl {x}, #{i:-32:31}
addvl {x}, {x}, #{i:-32:31}
addpl {x}, {x}, #{i:-32:31}
ptrue{c:,s} {p}.{c:b,h,s,d}, {c:pow2,vl1,vl2,vl3,vl4,vl5,vl6,vl7,vl8,vl16,vl32,mul4,mul3,all,#14}
pfalse {p}.b
rdffr {p}.b
rdffr{c:,s} {p}.b, {p}/z
wrffr {p}.b
setffr
ptest {p}, {p}.b
cnt{c:b,h,w,d} {x}, {c:pow2,vl1,vl7,vl16,mul4,mul3,all}, mul #{i:1:16}
{c:inc,dec}{c:b,h,w,d} {x}, {c:pow2,vl1,vl3,all,mul3}, mul #{i:1:16}
{c:inc,dec}{c:h ZZ.h,w ZZ.s,d ZZ.d}, {c:pow2,vl1,all}, mul #{i:1:16}
{c:sq,uq}{c:inc,dec}{c:b,h,w,d} {x}, {c:pow2,vl1,all}, mul #{i:1:16}
{c:sq,uq}{c:inc,dec}{c:b,h,w,d} {w}, {c:pow2,vl1,all}, mul #{i:1:16}
{c:sq,uq}{c:inc,dec}{c:h ZZ.h,w ZZ.s,d ZZ.d}, {c:pow2,vl1,all}, mul #{i:1:16}
while{c:lo,ls,lt,le,hi,hs,gt,ge} {p}.{c:b,h,s,d}, {c:x,w@r}{i:0:27}, {=r}{i:0:27}
while{c:rw,wr} {p}.{c:b,h,s,d}, {x}, {x}
cntp {x}, {p}, {p}.{c:b,h,s,d}
{c:inc,dec}p {x}, {p}.{c:b,h,s,d}
{c:inc,dec}p {z}.{c:h,s,d@t}, {p}.{=t}
{c:sq,uq}{c:inc,dec}p {x}, {p}.{c:b,h,s,d}
sq{c:inc,dec}p x{i:0:27@n}, {p}.{c:b,h,s,d}, w{=n}
uq{c:inc,dec}p {w}, {p}.{c:b,h,s,d}
{c:sq,uq}{c:inc,dec}p {z}.{c:h,s,d@t}, {p}.{=t}
{c:and,bic,eor,orr,orn,nor,nand,ands,bics,eors,orrs,orns,nors,nands} {p}.b, {p}/z, {p}.b, {p}.b
sel {p}.b, {p}, {p}.b, {p}.b
brk{c:a,b,as,bs} {p}.b, {p}/z, {p}.b
brk{c:a,b} {p}.b, {p}/m, {p}.b
brkn{c:,s} {p@a}.b, {p}/z, {p}.b, {=a}.b
brkp{c:a,b,as,bs} {p}.b, {p}/z, {p}.b, {p}.b
pfirst {p@a}.b, {p}, {=a}.b
pnext {p@a}.{c:b,h,s,d@t}, {p}, {=a}.{=t}
punpk{c:hi,lo} {p}.h, {p}.b
{c:zip1,zip2,uzp1,uzp2,trn1,trn2} {p}.{c:b,h,s,d@t}, {p}.{=t}, {p}.{=t}
rev {p}.{c:b,h,s,d@t}, {p}.{=t}
cterm{c:eq,ne} {c:x,w@r}{i:0:27}, {=r}{i:0:27}
{c:add,sub,sqadd,uqadd,sqsub,uqsub} {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}
{c:and,orr,eor,bic} {z}.d, {z}.d, {z}.d
{c:add,sub,subr,smax,umax,smin,umin,sabd,uabd,mul,smulh,umulh,orr,eor,and,bic,asr,lsr,lsl,asrr,lsrr,lslr} {z@a}.{c:b,h,s,d@t}, {pl}/m, {=a}.{=t}, {z}.{=t}
{c:sdiv,udiv,sdivr,udivr} {z@a}.{c:s,d@t}, {pl}/m, {=a}.{=t}, {z}.{=t}
{c:abs,neg,cls,clz,cnt,cnot,not,sxtb,uxtb} {z}.{c:h,s,d@t}, {pl}/m, {z}.{=t}
{c:abs,neg,cls,clz,cnt,cnot,not} {z}.b, {pl}/m, {z}.b
{c:sxth,uxth} {z}.{c:s,d@t}, {pl}/m, {z}.{=t}
{c:sxtw,uxtw} {z}.d, {pl}/m, {z}.d
{c:add,sub,subr,sqadd,uqadd,sqsub,uqsub} {z@a}.{c:b,h,s,d@t}, {=a}.{=t}, #{i:0:255}
{c:add,sub,subr,sqadd,uqadd,sqsub,uqsub} {z@a}.{c:h,s,d@t}, {=a}.{=t}, #{i:0:255}, lsl #8
{c:smax,smin} {z@a}.{c:b,h,s,d@t}, {=a}.{=t}, #{i:-128:127}
{c:umax,umin} {z@a}.{c:b,h,s,d@t}, {=a}.{=t}, #{i:0:255}
mul {z@a}.{c:b,h,s,d@t}, {=a}.{=t}, #{i:-128:127}
{c:and,orr,eor} {z@a}.d, {=a}.d, #{c:0xff,0xf0f0f0f0f0f0f0f0,0x1,0x7fffffffffffffff,0xffff0000ffff0000,0x3333333333333333}
{c:and,orr,eor} {z@a}.s, {=a}.s, #{c:0xff,0xf0f0f0f0,0x1,0x7fffffff,0xffff0000}
dupm {z}.{c:d,s}, #{c:0xff,0xf0f0f0f0,0x1,0xffff0000}
{c:asr,lsr,lsl} {z}.b, {z}.b, #{i:1:7}
{c:asr,lsr,lsl} {z}.h, {z}.h, #{i:1:15}
{c:asr,lsr,lsl} {z}.s, {z}.s, #{i:1:31}
{c:asr,lsr,lsl} {z}.d, {z}.d, #{i:1:63}
{c:asr,lsr,lsl,asrd,srshr,urshr} {z@a}.{c:b@t}, {pl}/m, {=a}.{=t}, #{i:1:7}
{c:asr,lsr,asrd,srshr,urshr} {z@a}.{c:s@t}, {pl}/m, {=a}.{=t}, #{i:1:32}
{c:lsl,sqshl,uqshl,sqshlu} {z@a}.{c:h@t}, {pl}/m, {=a}.{=t}, #{i:0:15}
{c:lsl,sqshl,uqshl,sqshlu} {z@a}.{c:d@t}, {pl}/m, {=a}.{=t}, #{i:0:63}
{c:asr,lsr,lsl} {z}.{c:b,h,s@t}, {z}.{=t}, {z}.d
{c:asr,lsr,lsl} {z@a}.{c:b,h,s@t}, {pl}/m, {=a}.{=t}, {z}.d
{c:mla,mls,mad,msb} {z}.{c:b,h,s,d@t}, {pl}/m, {z}.{=t}, {z}.{=t}
cmp{c:eq,ne,ge,gt,hi,hs} {p}.{c:b,h,s,d@t}, {pl}/z, {z}.{=t}, {z}.{=t}
cmp{c:eq,ne,ge,gt,lt,le,hi,hs,lo,ls} {p}.{c:b,h,s@t}, {pl}/z, {z}.{=t}, {z}.d
cmp{c:eq,ne,ge,gt,lt,le} {p}.{c:b,h,s,d@t}, {pl}/z, {z}.{=t}, #{i:-16:15}
cmp{c:hi,hs,lo,ls} {p}.{c:b,h,s,d@t}, {pl}/z, {z}.{=t}, #{i:0:127}
sel {z}.{c:b,h,s,d@t}, {p}, {z}.{=t}, {z}.{=t}
dup {z}.{c:b,h,s@t}, w{i:0:27}
dup {z}.d, x{i:0:27}
dup {z}.{c:b,h,s,d}, #{i:-128:127}
dup {z}.{c:h,s,d}, #{i:-128:127}, lsl #8
dup {z}.b, {z}.b[{i:0:15}]
dup {z}.h, {z}.h[{i:0:7}]
dup {z}.s, {z}.s[{i:0:3}]
dup {z}.d, {z}.d[{i:0:1}]
dup {z}.q, {z}.q[0]
mov {z}.{c:b,h,s,d@t}, {pl}/{c:m,z}, #{i:-128:127}
mov {z}.{c:h,s,d@t}, {pl}/{c:m,z}, #{i:-128:127}, lsl #8
mov {z}.{c:b,h,s}, {pl}/m, w{i:0:27}
mov {z}.d, {pl}/m, x{i:0:27}
mov {z}.{c:b,h,s,d@t}, {pl}/m, {=t}{i:0:31}
index {z}.{c:b,h,s,d}, #{i:-16:15}, #{i:-16:15}
index {z}.{c:b,h,s}, w{i:0:27}, #{i:-16:15}
index {z}.{c:b,h,s}, #{i:-16:15}, w{i:0:27}
index {z}.d, x{i:0:27}, x{i:0:27}
{c:uaddv,smaxv,umaxv,sminv,uminv,orv,eorv,andv} {c:d,b,b,b,b,b,b,b} {i:0:31}, {pl}, {z}.b
uaddv d{i:0:31}, {pl}, {z}.{c:b,h,s,d}
saddv d{i:0:31}, {pl}, {z}.{c:b,h,s}
{c:smaxv,umaxv,sminv,uminv,orv,eorv,andv} s{i:0:31}, {pl}, {z}.s
{c:smaxv,umaxv,sminv,uminv,orv,eorv,andv} d{i:0:31}, {pl}, {z}.d
{c:lasta,lastb} w{i:0:27}, {pl}, {z}.{c:b,h,s}
{c:lasta,lastb} x{i:0:27}, {pl}, {z}.d
{c:lasta,lastb} {c:b,h,s,d@t}{i:0:31}, {pl}, {z}.{=t}
{c:clasta,clastb} w{i:0:27@r}, {pl}, w{=r}, {z}.{c:b,h,s}
{c:clasta,clastb} x{i:0:27@r}, {pl}, x{=r}, {z}.d
{c:clasta,clastb} {c:b,h,s,d@t}{i:0:31@r}, {pl}, {=t}{=r}, {z}.{=t}
{c:clasta,clastb} {z@a}.{c:b,h,s,d@t}, {pl}, {=a}.{=t}, {z}.{=t}
splice {z@a}.{c:b,h,s,d@t}, {pl}, {=a}.{=t}, {z}.{=t}
compact {z}.{c:s,d@t}, {pl}, {z}.{=t}
{c:zip1,zip2,uzp1,uzp2,trn1,trn2} {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}
rev {z}.{c:b,h,s,d@t}, {z}.{=t}
revb {z}.{c:h,s,d@t}, {pl}/m, {z}.{=t}
revh {z}.{c:s,d@t}, {pl}/m, {z}.{=t}
revw {z}.d, {pl}/m, {z}.d
rbit {z}.{c:b,h,s,d@t}, {pl}/m, {z}.{=t}
{c:sunpklo,sunpkhi,uunpklo,uunpkhi} {c:ZZ.h&ZZ.b,ZZ.s&ZZ.h,ZZ.d&ZZ.s}
tbl {z}.{c:b,h,s,d@t}, LB{z}.{=t}RB, {z}.{=t}
insr {z}.{c:b,h,s}, w{i:0:27}
insr {z}.d, x{i:0:27}
insr {z}.{c:b,h,s,d@t}, {=t}{i:0:31}
ext {z@a}.b, {=a}.b, {z}.b, #{i:0:20}
adr {z}.{c:s,d@t}, [{z}.{=t}, {z}.{=t}{c:,, lsl #1,, lsl #2,, lsl #3}]
adr {z}.d, [{z}.d, {z}.d, {c:sxtw,uxtw}{c:, #1, #3}]
movprfx {z@a}, {z}|{c:add,sub,mul,smax} {=a}.{c:b,h,s,d@t}, {pl}/m, {=a}.{=t}, {z}.{=t}
movprfx {z@a}.{c:b,h,s,d@t}, {pl@g}/{c:m,z}, {z}.{=t}|{c:add,sub,mul,umin} {=a}.{=t}, {=g}/m, {=a}.{=t}, {z}.{=t}
mov x26, #{i:0:200}|ld1{c:b ZZ.b,b ZZ.h,b ZZ.s,b ZZ.d,sb ZZ.h,sb ZZ.s,sb ZZ.d}, {pl}/z, [x28, x26]
mov x26, #{i:0:100}|ld1{c:h ZZ.h,h ZZ.s,h ZZ.d,sh ZZ.s,sh ZZ.d}, {pl}/z, [x28, x26, lsl #1]
mov x26, #{i:0:50}|ld1{c:w ZZ.s,w ZZ.d,sw ZZ.d}, {pl}/z, [x28, x26, lsl #2]
mov x26, #{i:0:25}|ld1d {z}.d, {pl}/z, [x28, x26, lsl #3]
ld1{c:b ZZ.b,b ZZ.h,b ZZ.d,sb ZZ.s,h ZZ.h,h ZZ.s,sh ZZ.d,w ZZ.s,w ZZ.d,sw ZZ.d,d ZZ.d}, {pl}/z, [x28, #{i:0:7}, mul vl]
mov x26, #{i:0:200}|st1{c:b ZZ.b,b ZZ.h,b ZZ.s,b ZZ.d}, {pl}, [x28, x26]
mov x26, #{i:0:50}|st1{c:w ZZ.s,w ZZ.d,h ZZ.h,h ZZ.d}, {pl}, [x28, x26, lsl #{c:2}]
st1{c:b ZZ.b,b ZZ.s,h ZZ.h,h ZZ.d,w ZZ.s,w ZZ.d,d ZZ.d}, {pl}, [x28, #{i:0:7}, mul vl]
ld1r{c:b ZZ.b,b ZZ.h,h ZZ.s,w ZZ.d,d ZZ.d,sb ZZ.h,sh ZZ.d,sw ZZ.d}, {pl}/z, [x28, #{i:0:63}]
ld1rq{c:b ZZ.b,h ZZ.h,w ZZ.s,d ZZ.d}, {pl}/z, [x28, #{c:0,16,32,-16}]
ld{c:2,3,4}{c:b,h,w,d@t} LB{c:z0,z5,z30}.{=t}-REGLISTRB, {pl}/z, [x28, #{c:0,3,6,-3}, mul vl]
st{c:2,3,4}{c:b,h,w,d@t} LB{c:z0,z5,z30}.{=t}-REGLISTRB, {pl}, [x28, #{c:0,3,6,9}, mul vl]
ldnt1{c:b,h,w,d@t} LBZZ.{=t}RB, {pl}/z, [x28, #{i:0:7}, mul vl]
stnt1{c:b,h,w,d@t} LBZZ.{=t}RB, {pl}, [x28, #{i:0:7}, mul vl]
index z26.s, #0, #{i:0:12}|{c:ld1,ldff1}{c:b,sb,h,sh,w} {zn}.s, {pl}/z, [x28, z26.s, {c:uxtw,sxtw}]
index z26.s, #0, #{i:0:12}|{c:ld1,ldff1}{c:h,sh} {zn}.s, {pl}/z, [x28, z26.s, {c:uxtw,sxtw} #1]
index z26.s, #0, #{i:0:12}|{c:ld1,ldff1}w {zn}.s, {pl}/z, [x28, z26.s, {c:uxtw,sxtw} #2]
index z26.d, #0, #{i:0:15}|{c:ld1,ldff1}{c:b,sb,h,sh,w,sw,d} {zn}.d, {pl}/z, [x28, z26.d{c:,& uxtw,& sxtw}]
index z26.d, #0, #{i:0:12}|{c:ld1,ldff1}{c:h,sh} {zn}.d, {pl}/z, [x28, z26.d, {c:lsl,uxtw,sxtw} #1]
index z26.d, #0, #{i:0:12}|{c:ld1,ldff1}{c:w,sw} {zn}.d, {pl}/z, [x28, z26.d, {c:lsl,uxtw,sxtw} #2]
index z26.d, #0, #{i:0:12}|{c:ld1,ldff1}d {zn}.d, {pl}/z, [x28, z26.d, {c:lsl,uxtw,sxtw} #3]
index z26.d, x28, #{i:0:15}|{c:ld1,ldff1}{c:b,sb} {zn}.d, {pl}/z, [z26.d, #{i:0:31}]|mov z26.d, #0
index z26.d, x28, #{i:0:15}|{c:ld1,ldff1}{c:h,sh} {zn}.d, {pl}/z, [z26.d, #{c:0,2,30,62}]|mov z26.d, #0
index z26.d, x28, #{i:0:15}|{c:ld1,ldff1}{c:w,sw} {zn}.d, {pl}/z, [z26.d, #{c:0,4,60,124}]|mov z26.d, #0
index z26.d, x28, #{i:0:15}|{c:ld1,ldff1}d {zn}.d, {pl}/z, [z26.d, #{c:0,8,248}]|mov z26.d, #0
index z26.s, w28, #{i:0:15}|{c:ld1,ldff1}{c:b,sb,h,sh,w} {zn}.s, {pl}/z, [z26.s{c:,& #0}]|mov z26.d, #0
index z26.d, x28, #{i:0:15}|ldnt1{c:b,sb,h,sh,w,sw,d} {zn}.d, {pl}/z, [z26.d, xzr]|mov z26.d, #0
index z26.s, w28, #{i:0:15}|ldnt1{c:b,sb,h,sh,w} {zn}.s, {pl}/z, [z26.s, xzr]|mov z26.d, #0
index z26.s, #0, #{i:0:12}|st1{c:b,h,w} {zn}.s, {pl}, [x28, z26.s, {c:uxtw,sxtw}]
index z26.s, #0, #{i:0:12}|st1h {zn}.s, {pl}, [x28, z26.s, {c:uxtw,sxtw} #1]
index z26.s, #0, #{i:0:12}|st1w {zn}.s, {pl}, [x28, z26.s, {c:uxtw,sxtw} #2]
index z26.d, #0, #{i:0:15}|st1{c:b,h,w,d} {zn}.d, {pl}, [x28, z26.d{c:,& uxtw,& sxtw}]
index z26.d, #0, #{i:0:12}|st1h {zn}.d, {pl}, [x28, z26.d, {c:lsl,uxtw,sxtw} #1]
index z26.d, #0, #{i:0:12}|st1w {zn}.d, {pl}, [x28, z26.d, {c:lsl,uxtw,sxtw} #2]
index z26.d, #0, #{i:0:12}|st1d {zn}.d, {pl}, [x28, z26.d, {c:lsl,uxtw,sxtw} #3]
index z26.d, x28, #{i:0:15}|st1{c:b,h,w,d} {zn}.d, {pl}, [z26.d]|mov z26.d, #0
index z26.s, w28, #{i:0:15}|st1{c:b,h,w} {zn}.s, {pl}, [z26.s, #{c:0,4}]|mov z26.d, #0
index z26.d, x28, #{i:0:15}|stnt1{c:b,h,w,d} {zn}.d, {pl}, [z26.d, xzr]|mov z26.d, #0
index z26.s, #0, #{i:0:12}|prfb pldl1keep, {pl}, [x28, z26.s, uxtw]
index z26.s, #0, #{i:0:12}|prfh pldl1strm, {pl}, [x28, z26.s, sxtw #1]
index z26.d, #0, #{i:0:12}|prfw pstl1keep, {pl}, [x28, z26.d, uxtw #2]
index z26.d, #0, #{i:0:12}|prfd pldl3keep, {pl}, [x28, z26.d, lsl #3]
index z26.d, x28, #8|prf{c:b,h,w,d} pldl2strm, {pl}, [z26.d, #{c:0,8}]|mov z26.d, #0
{c:fadd,fsub,fmul,fsubr,fmaxnm,fminnm,fmax,fmin,fabd,fscale,fmulx,fdivr,fdiv} {z@a}.{c:h,s,d@t}, {pl}/m, {=a}.{=t}, {z}.{=t}
{c:fadd,fsub,fsubr} {z@a}.{c:h,s,d@t}, {pl}/m, {=a}.{=t}, #{c:0.5,1.0}
{c:fmaxnm,fminnm,fmax,fmin} {z@a}.{c:h,s,d@t}, {pl}/m, {=a}.{=t}, #{c:0.0,1.0}
fmul {z@a}.{c:h,s,d@t}, {pl}/m, {=a}.{=t}, #{c:0.5,2.0}
ftmad {z@a}.{c:h,s,d@t}, {=a}.{=t}, {z}.{=t}, #{i:0:7}
{c:fadd,fsub,fmul,ftsmul,frecps,frsqrts} {z}.{c:h,s,d@t}, {z}.{=t}, {z}.{=t}
{c:faddv,fmaxnmv,fminnmv,fmaxv,fminv} {c:h,s,d@t}{i:0:31}, {pl}, {z}.{=t}
fadda {c:h,s,d@t}{i:0:31@a}, {pl}, {=t}{=a}, {z}.{=t}
{c:frecpe,frsqrte} {z}.{c:h,s,d@t}, {z}.{=t}
{c:fcmge,fcmgt,fcmlt,fcmle,fcmeq,fcmne} {p}.{c:h,s,d@t}, {pl}/z, {z}.{=t}, #0.0
{c:fcmge,fcmgt,fcmeq,fcmne,fcmuo,facge,facgt} {p}.{c:h,s,d@t}, {pl}/z, {z}.{=t}, {z}.{=t}
{c:fmla,fmls,fnmla,fnmls,fmad,fmsb,fnmad,fnmsb} {z}.{c:h,s,d@t}, {pl}/m, {z}.{=t}, {z}.{=t}
{c:frintn,frintp,frintm,frintz,frinta,frintx,frinti,frecpx,fsqrt} {z}.{c:h,s,d@t}, {pl}/m, {z}.{=t}
fcvt {c:ZZ.h&PL/m&ZZ.s,ZZ.s&PL/m&ZZ.h,ZZ.h&PL/m&ZZ.d,ZZ.d&PL/m&ZZ.h,ZZ.s&PL/m&ZZ.d,ZZ.d&PL/m&ZZ.s}
{c:fcvtzs,fcvtzu} {c:ZZ.h&PL/m&ZZ.h,ZZ.s&PL/m&ZZ.h,ZZ.d&PL/m&ZZ.h,ZZ.s&PL/m&ZZ.s,ZZ.d&PL/m&ZZ.s,ZZ.s&PL/m&ZZ.d,ZZ.d&PL/m&ZZ.d}
{c:scvtf,ucvtf} {c:ZZ.h&PL/m&ZZ.h,ZZ.h&PL/m&ZZ.s,ZZ.h&PL/m&ZZ.d,ZZ.s&PL/m&ZZ.s,ZZ.d&PL/m&ZZ.s,ZZ.s&PL/m&ZZ.d,ZZ.d&PL/m&ZZ.d}
{c:fmla,fmls} {z}.h, {z}.h, z{i:0:7}.h[{i:0:7}]
{c:fmla,fmls,fmul} {z}.s, {z}.s, z{i:0:7}.s[{i:0:3}]
{c:fmla,fmls,fmul} {z}.d, {z}.d, z{i:0:15}.d[{i:0:1}]
fmul {z}.h, {z}.h, z{i:0:7}.h[{i:0:7}]
fdup {z}.{c:h,s,d}, #{c:0.5,1.0,-2.0,31.0,0.125,-1.9375}
fcpy {z}.{c:h,s,d}, {pl}/m, #{c:0.5,1.0,-2.0,31.0,0.125,-1.9375}
fexpa {z}.{c:h,s,d@t}, {z}.{=t}
ftssel {z}.{c:h,s,d@t}, {z}.{=t}, {z}.{=t}
fcadd {z@a}.{c:h,s,d@t}, {pl}/m, {=a}.{=t}, {z}.{=t}, #{c:90,270}
fcmla {z}.{c:h,s,d@t}, {pl}/m, {z}.{=t}, {z}.{=t}, #{c:0,90,180,270}
fcmla {z}.h, {z}.h, z{i:0:7}.h[{i:0:3}], #{c:0,90,180,270}
fcmla {z}.s, {z}.s, z{i:0:15}.s[{i:0:1}], #{c:0,90,180,270}
{c:faddp,fmaxnmp,fmaxp,fminnmp,fminp} {z@a}.{c:h,s,d@t}, {pl}/m, {=a}.{=t}, {z}.{=t}
fcvtlt {c:ZZ.s&PL/m&ZZ.h,ZZ.d&PL/m&ZZ.s}
fcvtnt {c:ZZ.h&PL/m&ZZ.s,ZZ.s&PL/m&ZZ.d}
{c:fcvtx,fcvtxnt} {z}.s, {pl}/m, {z}.d
flogb {z}.{c:h,s,d@t}, {pl}/m, {z}.{=t}
{c:fmlalb,fmlalt,fmlslb,fmlslt} {z}.s, {z}.h, {z}.h
{c:fmlalb,fmlalt,fmlslb,fmlslt} {z}.s, {z}.h, z{i:0:7}.h[{i:0:7}]
{c:mul,smulh,umulh,pmul,sqdmulh,sqrdmulh} {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}
{c:mul,sqdmulh,sqrdmulh,mla,mls,sqrdmlah,sqrdmlsh} {z}.h, {z}.h, z{i:0:7}.h[{i:0:7}]
{c:mul,sqdmulh,sqrdmulh,mla,mls,sqrdmlah,sqrdmlsh} {z}.s, {z}.s, z{i:0:7}.s[{i:0:3}]
{c:mul,sqdmulh,sqrdmulh,mla,mls,sqrdmlah,sqrdmlsh} {z}.d, {z}.d, z{i:0:15}.d[{i:0:1}]
{c:sqrdmlah,sqrdmlsh} {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}
{c:smlalb,smlalt,umlalb,umlalt,smlslb,smlslt,umlslb,umlslt,smullb,smullt,umullb,umullt,sqdmullb,sqdmullt,sqdmlalb,sqdmlalt,sqdmlslb,sqdmlslt,sqdmlalbt,sqdmlslbt,saddlb,saddlt,uaddlb,uaddlt,ssublb,ssublt,usublb,usublt,sabdlb,sabdlt,uabdlb,uabdlt,saddlbt,ssublbt,ssubltb,sabalb,sabalt,uabalb,uabalt} {c:ZZ.h&ZZ.b&ZZ.b,ZZ.s&ZZ.h&ZZ.h,ZZ.d&ZZ.s&ZZ.s}
{c:pmullb,pmullt} {c:ZZ.h&ZZ.b&ZZ.b,ZZ.d&ZZ.s&ZZ.s}
{c:smlalb,smlalt,umlalb,umlalt,smlslb,smlslt,umlslb,umlslt,smullb,smullt,umullb,umullt,sqdmullb,sqdmullt,sqdmlalb,sqdmlalt,sqdmlslb,sqdmlslt} {z}.s, {z}.h, z{i:0:7}.h[{i:0:7}]
{c:smlalb,smlalt,umlalb,umlalt,smlslb,smlslt,umlslb,umlslt,smullb,smullt,umullb,umullt,sqdmullb,sqdmullt,sqdmlalb,sqdmlalt,sqdmlslb,sqdmlslt} {z}.d, {z}.s, z{i:0:15}.s[{i:0:3}]
{c:saddwb,saddwt,uaddwb,uaddwt,ssubwb,ssubwt,usubwb,usubwt} {c:ZZ.h&ZZ.h&ZZ.b,ZZ.s&ZZ.s&ZZ.h,ZZ.d&ZZ.d&ZZ.s}
{c:sshllb,sshllt,ushllb,ushllt} {c:ZZ.h&ZZ.b&#3,ZZ.s&ZZ.h&#11,ZZ.d&ZZ.s&#0,ZZ.d&ZZ.s&#31}
{c:addhnb,addhnt,subhnb,subhnt,raddhnb,raddhnt,rsubhnb,rsubhnt} {c:ZZ.b&ZZ.h&ZZ.h,ZZ.h&ZZ.s&ZZ.s,ZZ.s&ZZ.d&ZZ.d}
{c:shrnb,shrnt,rshrnb,rshrnt,sqshrnb,sqshrnt,sqrshrnb,sqrshrnt,uqshrnb,uqshrnt,uqrshrnb,uqrshrnt,sqshrunb,sqshrunt,sqrshrunb,sqrshrunt} {c:ZZ.b&ZZ.h&#1,ZZ.b&ZZ.h&#8,ZZ.h&ZZ.s&#5,ZZ.h&ZZ.s&#16,ZZ.s&ZZ.d&#1,ZZ.s&ZZ.d&#32}
{c:sqxtnb,sqxtnt,uqxtnb,uqxtnt,sqxtunb,sqxtunt} {c:ZZ.b&ZZ.h,ZZ.h&ZZ.s,ZZ.s&ZZ.d}
{c:sadalp,uadalp} {c:ZZ.h&PL/m&ZZ.b,ZZ.s&PL/m&ZZ.h,ZZ.d&PL/m&ZZ.s}
{c:shadd,uhadd,shsub,uhsub,shsubr,uhsubr,srhadd,urhadd,sqadd,uqadd,sqsub,uqsub,sqsubr,uqsubr,suqadd,usqadd,sqrshl,uqrshl,srshl,urshl,sqshl,uqshl,sqrshlr,uqrshlr,srshlr,urshlr,sqshlr,uqshlr,addp,smaxp,umaxp,sminp,uminp} {z@a}.{c:b,h,s,d@t}, {pl}/m, {=a}.{=t}, {z}.{=t}
{c:sqshl,uqshl,sqshlu} {z@a}.{c:b,h,s,d@t}, {pl}/m, {=a}.{=t}, #{c:0,1,5,7}
{c:srshr,urshr} {z@a}.{c:b,h,s,d@t}, {pl}/m, {=a}.{=t}, #{c:1,3,8}
{c:sqabs,sqneg} {z}.{c:b,h,s,d@t}, {pl}/m, {z}.{=t}
{c:urecpe,ursqrte} {z}.s, {pl}/m, {z}.s
{c:saba,uaba} {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}
{c:srsra,ursra,ssra,usra,sri} {z}.{c:b,h,s,d@t}, {z}.{=t}, #{c:1,2,8}
sli {z}.{c:b,h,s,d@t}, {z}.{=t}, #{c:0,1,7}
{c:adclb,adclt,sbclb,sbclt} {z}.{c:s,d@t}, {z}.{=t}, {z}.{=t}
{c:eor3,bcax,bsl,bsl1n,bsl2n,nbsl} {z@a}.d, {=a}.d, {z}.d, {z}.d
xar {z@a}.{c:b,h,s,d@t}, {=a}.{=t}, {z}.{=t}, #{c:1,2,8}
{c:eorbt,eortb} {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}
{c:cadd,sqcadd} {z@a}.{c:b,h,s,d@t}, {=a}.{=t}, {z}.{=t}, #{c:90,270}
{c:cmla,sqrdcmlah} {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}, #{c:0,90,180,270}
{c:cmla,sqrdcmlah} {z}.h, {z}.h, z{i:0:7}.h[{i:0:3}], #{c:0,90,180,270}
{c:cmla,sqrdcmlah} {z}.s, {z}.s, z{i:0:15}.s[{i:0:1}], #{c:0,90,180,270}
cdot {c:ZZ.s&ZZ.b&ZZ.b,ZZ.d&ZZ.h&ZZ.h}, #{c:0,90,180,270}
cdot {z}.s, {z}.b, z{i:0:7}.b[{i:0:3}], #{c:0,90,180,270}
cdot {z}.d, {z}.h, z{i:0:15}.h[{i:0:1}], #{c:0,90,180,270}
{c:sdot,udot} {c:ZZ.s&ZZ.b&ZZ.b,ZZ.d&ZZ.h&ZZ.h}
{c:sdot,udot} {z}.s, {z}.b, z{i:0:7}.b[{i:0:3}]
{c:sdot,udot} {z}.d, {z}.h, z{i:0:15}.h[{i:0:1}]
{c:match,nmatch} {p}.{c:b,h@t}, {pl}/z, {z}.{=t}, {z}.{=t}
histcnt {z}.{c:s,d@t}, {pl}/z, {z}.{=t}, {z}.{=t}
histseg {z}.b, {z}.b, {z}.b
tbl {z}.{c:b,h,s,d@t}, LB{c:z0,z5,z30,z31@r}.{=t}, ZRN.{=t}RB, {z}.{=t}
tbx {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}
splice {z}.{c:b,h,s,d@t}, {pl}, LB{c:z0,z5,z30,z31@r}.{=t}, ZRN.{=t}RB
ext {z}.b, LB{c:z0,z5,z30,z31@r}.b, ZRN.bRB, #{i:0:15}
{c:whilege,whilegt,whilehi,whilehs} {p}.{c:b,h,s,d}, {c:x,w@r}{i:0:27}, {=r}{i:0:27}
{c:fabs,fneg} {z}.{c:h,s,d@t}, {pl}/m, {z}.{=t}
{c:sxth,uxth} {z}.{c:s,d@t}, {pl}/m, {z}.{=t}
{c:sxtw,uxtw} {z}.d, {pl}/m, {z}.d
movprfx {z@a}, {z}|{c:fadd,fmul,fmaxnm,fdiv} {=a}.{c:h,s,d@t}, {pl}/m, {=a}.{=t}, {z}.{=t}
movprfx {z@a}.{c:h,s,d@t}, {pl@g}/{c:m,z}, {z}.{=t}|{c:fsub,fmla,fmin} {=a}.{=t}, {=g}/m, {=a}.{=t}, {z}.{=t}
str {z}, [x28, #{i:0:20}, mul vl]
ldr {z}, [x28, #{i:0:20}, mul vl]
str {p}, [x28, #{i:0:20}, mul vl]
ldr {p}, [x28, #{i:0:20}, mul vl]
'''.strip().split('\n')
# SME=1: the blocks run in streaming mode with ZA on (mk.py); SME templates
# as often as the SVE ones. Loads into vertical tile slices use an all-true
# predicate: QEMU 8.2 leaves inactive elements of a vertical slice as they
# were (the Arm ARM sets them to zero; tests/vplat/a64/sme.c checks it).
# The 8-bit SMOPA / UMOPA / SUMOPA / USMOPA into 32-bit tiles are left to
# sme.c too: QEMU 8.2 puts their sums in the wrong rows; so is UMOPA into
# 64-bit tiles (QEMU 8.2 sign-extends 16-bit products of 2^31 or more).
SME_TEMPLATES = r'''
fmop{c:a,s} za{i:0:3}.s, {pl}/m, {pl}/m, {z}.s, {z}.s
fmop{c:a,s} za{i:0:7}.d, {pl}/m, {pl}/m, {z}.d, {z}.d
fmop{c:a,s} za{i:0:3}.s, {pl}/m, {pl}/m, {z}.h, {z}.h
bfmop{c:a,s} za{i:0:3}.s, {pl}/m, {pl}/m, {z}.h, {z}.h
{c:s,su,us}mop{c:a,s} za{i:0:7}.d, {pl}/m, {pl}/m, {z}.h, {z}.h
add{c:h,v}a za{i:0:3}.s, {pl}/m, {pl}/m, {z}.s
add{c:h,v}a za{i:0:7}.d, {pl}/m, {pl}/m, {z}.d
mova za0{c:h,v}.b[w{i:12:15}, {i:0:15}], {pl}/m, {z}.b
mova za{i:0:1}{c:h,v}.h[w{i:12:15}, {i:0:7}], {pl}/m, {z}.h
mova za{i:0:3}{c:h,v}.s[w{i:12:15}, {i:0:3}], {pl}/m, {z}.s
mova za{i:0:7}{c:h,v}.d[w{i:12:15}, {i:0:1}], {pl}/m, {z}.d
mova za{i:0:15}{c:h,v}.q[w{i:12:15}, 0], {pl}/m, {z}.q
mova {z}.b, {pl}/m, za0{c:h,v}.b[w{i:12:15}, {i:0:15}]
mova {z}.h, {pl}/m, za{i:0:1}{c:h,v}.h[w{i:12:15}, {i:0:7}]
mova {z}.s, {pl}/m, za{i:0:3}{c:h,v}.s[w{i:12:15}, {i:0:3}]
mova {z}.d, {pl}/m, za{i:0:7}{c:h,v}.d[w{i:12:15}, {i:0:1}]
mova {z}.q, {pl}/m, za{i:0:15}{c:h,v}.q[w{i:12:15}, 0]
mov x26, #{i:0:200}|ld1b LBza0h.b[w{i:12:15}, {i:0:15}]RB, {pl}/z, [x28, x26]
mov x26, #{i:0:100}|ld1h LBza{i:0:1}h.h[w{i:12:15}, {i:0:7}]RB, {pl}/z, [x28, x26, lsl #1]
mov x26, #{i:0:50}|ld1w LBza{i:0:3}h.s[w{i:12:15}, {i:0:3}]RB, {pl}/z, [x28, x26, lsl #2]
mov x26, #{i:0:25}|ld1d LBza{i:0:7}h.d[w{i:12:15}, {i:0:1}]RB, {pl}/z, [x28, x26, lsl #3]
mov x26, #{i:0:12}|ld1q LBza{i:0:15}h.q[w{i:12:15}, 0]RB, {pl}/z, [x28, x26, lsl #4]
mov x26, #{i:0:200}|ptrue p7.b|ld1b LBza0v.b[w{i:12:15}, {i:0:15}]RB, p7/z, [x28, x26]
mov x26, #{i:0:100}|ptrue p7.b|ld1h LBza{i:0:1}v.h[w{i:12:15}, {i:0:7}]RB, p7/z, [x28, x26, lsl #1]
mov x26, #{i:0:50}|ptrue p7.b|ld1w LBza{i:0:3}v.s[w{i:12:15}, {i:0:3}]RB, p7/z, [x28, x26, lsl #2]
mov x26, #{i:0:25}|ptrue p7.b|ld1d LBza{i:0:7}v.d[w{i:12:15}, {i:0:1}]RB, p7/z, [x28, x26, lsl #3]
mov x26, #{i:0:12}|ptrue p7.b|ld1q LBza{i:0:15}v.q[w{i:12:15}, 0]RB, p7/z, [x28, x26, lsl #4]
mov x26, #{i:0:200}|st1b LBza0{c:h,v}.b[w{i:12:15}, {i:0:15}]RB, {pl}, [x28, x26]
mov x26, #{i:0:100}|st1h LBza{i:0:1}{c:h,v}.h[w{i:12:15}, {i:0:7}]RB, {pl}, [x28, x26, lsl #1]
mov x26, #{i:0:50}|st1w LBza{i:0:3}{c:h,v}.s[w{i:12:15}, {i:0:3}]RB, {pl}, [x28, x26, lsl #2]
mov x26, #{i:0:25}|st1d LBza{i:0:7}{c:h,v}.d[w{i:12:15}, {i:0:1}]RB, {pl}, [x28, x26, lsl #3]
mov x26, #{i:0:12}|st1q LBza{i:0:15}{c:h,v}.q[w{i:12:15}, 0]RB, {pl}, [x28, x26, lsl #4]
{c:ldr,str} za[w{i:12:15}, {i:0:15@o}], [x28, #{=o}, mul vl]
zero LB{c:za,za0.d,za1.d&za3.d,za0.s,za1.s&za2.s,za0.h,za1.h,za7.d&za0.d&za5.d,za0.b}RB
revd {z}.q, {pl}/m, {z}.q
{c:s,u}clamp {z}.{c:b,h,s,d@t}, {z}.{=t}, {z}.{=t}
psel {p}, {p}, {p}.b[w{i:12:15}, {i:0:15}]
psel {p}, {p}, {p}.h[w{i:12:15}, {i:0:7}]
psel {p}, {p}, {p}.s[w{i:12:15}, {i:0:3}]
psel {p}, {p}, {p}.d[w{i:12:15}, {i:0:1}]
rdsvl {x}, #{i:-32:31}
add{c:svl,spl} {x}, {x}, #{i:-32:31}
'''.strip().split('\n')
if os.environ.get('SME'): TEMPLATES = SME_TEMPLATES * max(1, len(TEMPLATES) // len(SME_TEMPLATES)) + TEMPLATES
if os.environ.get('SVEPAT'): TEMPLATES = [t for t in TEMPLATES if re.search(os.environ['SVEPAT'], t)]
SIZE = {'b': 0, 'h': 1, 's': 2, 'w': 2, 'd': 3}


def inst(t):
    env = {}

    def rep1(k):
        if k == 'z': return 'z%d' % R.randrange(32)
        if k == 'p': return 'p%d' % R.randrange(16)
        if k == 'pl': return 'p%d' % R.randrange(8)
        if k == 'zn': return 'z%d' % R.randrange(26)
        if k == 'x': return 'x%d' % R.randrange(28)
        if k == 'w': return 'w%d' % R.randrange(28)
        if k.startswith('i:'):
            a, b = map(int, k[2:].split(':'))
            return str(R.randint(a, b))
        if k.startswith('c:'): return R.choice(k[2:].split(','))
        raise Exception(k)

    def rep(m):
        k = m.group(1)
        if k.startswith('='): return env[k[1:]]
        name = None
        if '@' in k: k, name = k.rsplit('@', 1)
        v = rep1(k)
        if name: env[name] = v
        return v
    s = re.sub(r'\{([^}]*)\}', rep, t)
    s = re.sub(r'ZZ', lambda m: 'z%d' % R.randrange(32), s)
    s = re.sub(r'PL', lambda m: 'p%d' % R.randrange(8), s)
    s = re.sub(r'ZRN', lambda m: 'z%d' % ((int(env['r'][1:]) + 1) % 32), s) if 'r' in env else s
    s = s.replace('&', ', ')
    # register lists: LBzN.t-REGLISTRB -> {zN.t, zN+1.t, ..}
    mm = re.search(r'LB(z\d+)\.(\w)-REGLISTRB', s)
    if mm:
        cnt = int(re.match(r'[a-z]+?(\d)', s.split('|')[-1].strip()).group(1))
        r0 = int(mm.group(1)[1:])
        regs = ', '.join('z%d.%s' % ((r0 + k) % 32, mm.group(2)) for k in range(cnt))
        s = s.replace(mm.group(0), '{' + regs + '}')
    return s.replace('LB', '{').replace('RB', '}')


out = []
for b in range(nblocks):
    out.append('.balign 4\nblock%d:' % b)
    for k in range(ninsn):
        for line in inst(R.choice(TEMPLATES)).split('|'):
            out.append('    ' + line.strip())
    out.append('    ret')
print('\n'.join(out))
