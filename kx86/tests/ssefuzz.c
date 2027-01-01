/* random inputs through every SSE/SSE2 operation; one hash per operation so engines can be diffed */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
typedef uint64_t u64; typedef struct { u64 a, b; } __attribute__((aligned(16))) V;
static u64 s=0x9e3779b97f4a7c15ull; static u64 rnd(void){s^=s<<13;s^=s>>7;s^=s<<17;return s;}
static const u64 D[]={0,1ull<<63,0x3ff0000000000000,0xbff8000000000000,0x7ff0000000000000,0xfff0000000000000,0x7ff8000000000000,0x7ff0000000000001,1,0x41dfffffffc00000,0xc1e0000000000000,0x7fefffffffffffff};
static const uint32_t F[]={0,1u<<31,0x3f800000,0xbfc00000,0x7f800000,0xff800000,0x7fc00000,0x7f800001,1,0x4f000000,0xcf000000,0x7f7fffff};
static u64 val(void){switch(rnd()%4){case 0:return D[rnd()%12];case 1:return F[rnd()%12]|(u64)F[rnd()%12]<<32;case 2:{double d=(double)(int64_t)rnd()/(1ull<<(rnd()%63));u64 v;memcpy(&v,&d,8);return v;}}return rnd();}
#define N 400
static V A[N],B[N];
#define T(name,ins) __attribute__((noinline)) static void name(void){u64 h=1469598103934665603ull;for(int i=0;i<N;i++){V x=A[i],y=B[i];__asm__ volatile("movdqa %0,%%xmm1\n\tmovdqa %1,%%xmm2\n\t" ins "\n\tmovdqa %%xmm1,%0":"+m"(x):"m"(y):"xmm1","xmm2","cc");h=(h^x.a)*1099511628211ull;h=(h^x.b)*1099511628211ull;}printf("%-14s %016llx\n",#name,(unsigned long long)h);}
#define G(name,ins) __attribute__((noinline)) static void name(void){u64 h=1469598103934665603ull;for(int i=0;i<N;i++){V x=A[i],y=B[i];u64 r=y.b,q=0;__asm__ volatile("movdqa %2,%%xmm1\n\tmovdqa %3,%%xmm2\n\t" ins "\n\tmovdqa %%xmm1,%2":"+a"(r),"+d"(q),"+m"(x):"m"(y):"xmm1","xmm2","cc");h=(h^x.a^r)*1099511628211ull;h=(h^x.b^q)*1099511628211ull;}printf("%-14s %016llx\n",#name,(unsigned long long)h);}
T(t_paddb,"paddb %%xmm2,%%xmm1")
T(t_paddw,"paddw %%xmm2,%%xmm1")
T(t_paddd,"paddd %%xmm2,%%xmm1")
T(t_paddq,"paddq %%xmm2,%%xmm1")
T(t_psubb,"psubb %%xmm2,%%xmm1")
T(t_psubw,"psubw %%xmm2,%%xmm1")
T(t_psubd,"psubd %%xmm2,%%xmm1")
T(t_psubq,"psubq %%xmm2,%%xmm1")
T(t_pand,"pand %%xmm2,%%xmm1")
T(t_por,"por %%xmm2,%%xmm1")
T(t_pxor,"pxor %%xmm2,%%xmm1")
T(t_pandn,"pandn %%xmm2,%%xmm1")
T(t_pcmpeqb,"pcmpeqb %%xmm2,%%xmm1")
T(t_pcmpeqw,"pcmpeqw %%xmm2,%%xmm1")
T(t_pcmpeqd,"pcmpeqd %%xmm2,%%xmm1")
T(t_pcmpgtb,"pcmpgtb %%xmm2,%%xmm1")
T(t_pcmpgtw,"pcmpgtw %%xmm2,%%xmm1")
T(t_pcmpgtd,"pcmpgtd %%xmm2,%%xmm1")
T(t_pmaxub,"pmaxub %%xmm2,%%xmm1")
T(t_pmaxsw,"pmaxsw %%xmm2,%%xmm1")
T(t_pminub,"pminub %%xmm2,%%xmm1")
T(t_pminsw,"pminsw %%xmm2,%%xmm1")
T(t_pmullw,"pmullw %%xmm2,%%xmm1")
T(t_pmulhw,"pmulhw %%xmm2,%%xmm1")
T(t_pmulhuw,"pmulhuw %%xmm2,%%xmm1")
T(t_pmuludq,"pmuludq %%xmm2,%%xmm1")
T(t_pmaddwd,"pmaddwd %%xmm2,%%xmm1")
T(t_psadbw,"psadbw %%xmm2,%%xmm1")
T(t_paddusb,"paddusb %%xmm2,%%xmm1")
T(t_paddusw,"paddusw %%xmm2,%%xmm1")
T(t_paddsb,"paddsb %%xmm2,%%xmm1")
T(t_paddsw,"paddsw %%xmm2,%%xmm1")
T(t_psubusb,"psubusb %%xmm2,%%xmm1")
T(t_psubusw,"psubusw %%xmm2,%%xmm1")
T(t_psubsb,"psubsb %%xmm2,%%xmm1")
T(t_psubsw,"psubsw %%xmm2,%%xmm1")
T(t_pavgb,"pavgb %%xmm2,%%xmm1")
T(t_pavgw,"pavgw %%xmm2,%%xmm1")
T(t_packsswb,"packsswb %%xmm2,%%xmm1")
T(t_packssdw,"packssdw %%xmm2,%%xmm1")
T(t_packuswb,"packuswb %%xmm2,%%xmm1")
T(t_punpcklbw,"punpcklbw %%xmm2,%%xmm1")
T(t_punpcklwd,"punpcklwd %%xmm2,%%xmm1")
T(t_punpckldq,"punpckldq %%xmm2,%%xmm1")
T(t_punpcklqdq,"punpcklqdq %%xmm2,%%xmm1")
T(t_punpckhbw,"punpckhbw %%xmm2,%%xmm1")
T(t_punpckhwd,"punpckhwd %%xmm2,%%xmm1")
T(t_punpckhdq,"punpckhdq %%xmm2,%%xmm1")
T(t_punpckhqdq,"punpckhqdq %%xmm2,%%xmm1")
T(t_psllw,"psllw %%xmm2,%%xmm1")
T(t_pslld,"pslld %%xmm2,%%xmm1")
T(t_psllq,"psllq %%xmm2,%%xmm1")
T(t_psrlw,"psrlw %%xmm2,%%xmm1")
T(t_psrld,"psrld %%xmm2,%%xmm1")
T(t_psrlq,"psrlq %%xmm2,%%xmm1")
T(t_psraw,"psraw %%xmm2,%%xmm1")
T(t_psrad,"psrad %%xmm2,%%xmm1")
T(t_addps,"addps %%xmm2,%%xmm1")
T(t_addpd,"addpd %%xmm2,%%xmm1")
T(t_subps,"subps %%xmm2,%%xmm1")
T(t_subpd,"subpd %%xmm2,%%xmm1")
T(t_mulps,"mulps %%xmm2,%%xmm1")
T(t_mulpd,"mulpd %%xmm2,%%xmm1")
T(t_divps,"divps %%xmm2,%%xmm1")
T(t_divpd,"divpd %%xmm2,%%xmm1")
T(t_minps,"minps %%xmm2,%%xmm1")
T(t_minpd,"minpd %%xmm2,%%xmm1")
T(t_maxps,"maxps %%xmm2,%%xmm1")
T(t_maxpd,"maxpd %%xmm2,%%xmm1")
T(t_sqrtps,"sqrtps %%xmm2,%%xmm1")
T(t_sqrtpd,"sqrtpd %%xmm2,%%xmm1")
T(t_andps,"andps %%xmm2,%%xmm1")
T(t_andpd,"andpd %%xmm2,%%xmm1")
T(t_andnps,"andnps %%xmm2,%%xmm1")
T(t_andnpd,"andnpd %%xmm2,%%xmm1")
T(t_orps,"orps %%xmm2,%%xmm1")
T(t_orpd,"orpd %%xmm2,%%xmm1")
T(t_xorps,"xorps %%xmm2,%%xmm1")
T(t_xorpd,"xorpd %%xmm2,%%xmm1")
T(t_unpcklps,"unpcklps %%xmm2,%%xmm1")
T(t_unpcklpd,"unpcklpd %%xmm2,%%xmm1")
T(t_unpckhps,"unpckhps %%xmm2,%%xmm1")
T(t_unpckhpd,"unpckhpd %%xmm2,%%xmm1")
T(t_addss,"addss %%xmm2,%%xmm1")
T(t_addsd,"addsd %%xmm2,%%xmm1")
T(t_subss,"subss %%xmm2,%%xmm1")
T(t_subsd,"subsd %%xmm2,%%xmm1")
T(t_mulss,"mulss %%xmm2,%%xmm1")
T(t_mulsd,"mulsd %%xmm2,%%xmm1")
T(t_divss,"divss %%xmm2,%%xmm1")
T(t_divsd,"divsd %%xmm2,%%xmm1")
T(t_minss,"minss %%xmm2,%%xmm1")
T(t_minsd,"minsd %%xmm2,%%xmm1")
T(t_maxss,"maxss %%xmm2,%%xmm1")
T(t_maxsd,"maxsd %%xmm2,%%xmm1")
T(t_sqrtss,"sqrtss %%xmm2,%%xmm1")
T(t_sqrtsd,"sqrtsd %%xmm2,%%xmm1")
T(t_cvtss2sd,"cvtss2sd %%xmm2,%%xmm1")
T(t_cvtsd2ss,"cvtsd2ss %%xmm2,%%xmm1")
T(t_cvtps2pd,"cvtps2pd %%xmm2,%%xmm1")
T(t_cvtpd2ps,"cvtpd2ps %%xmm2,%%xmm1")
T(t_cvtdq2ps,"cvtdq2ps %%xmm2,%%xmm1")
T(t_cvtdq2pd,"cvtdq2pd %%xmm2,%%xmm1")
T(t_cvtps2dq,"cvtps2dq %%xmm2,%%xmm1")
T(t_cvttps2dq,"cvttps2dq %%xmm2,%%xmm1")
T(t_cvtpd2dq,"cvtpd2dq %%xmm2,%%xmm1")
T(t_cvttpd2dq,"cvttpd2dq %%xmm2,%%xmm1")
T(t_movss,"movss %%xmm2,%%xmm1")
T(t_movsd,"movsd %%xmm2,%%xmm1")
T(t_movhlps,"movhlps %%xmm2,%%xmm1")
T(t_movlhps,"movlhps %%xmm2,%%xmm1")
T(t_movups,"movups %%xmm2,%%xmm1")
T(t_paddb_m,"paddb %1,%%xmm1")
T(t_paddw_m,"paddw %1,%%xmm1")
T(t_paddd_m,"paddd %1,%%xmm1")
T(t_paddq_m,"paddq %1,%%xmm1")
T(t_psubb_m,"psubb %1,%%xmm1")
T(t_psubw_m,"psubw %1,%%xmm1")
T(t_psubd_m,"psubd %1,%%xmm1")
T(t_psubq_m,"psubq %1,%%xmm1")
T(t_pand_m,"pand %1,%%xmm1")
T(t_por_m,"por %1,%%xmm1")
T(t_pxor_m,"pxor %1,%%xmm1")
T(t_pandn_m,"pandn %1,%%xmm1")
T(t_pcmpeqb_m,"pcmpeqb %1,%%xmm1")
T(t_pcmpeqw_m,"pcmpeqw %1,%%xmm1")
T(t_pcmpeqd_m,"pcmpeqd %1,%%xmm1")
T(t_pcmpgtb_m,"pcmpgtb %1,%%xmm1")
T(t_pcmpgtw_m,"pcmpgtw %1,%%xmm1")
T(t_pcmpgtd_m,"pcmpgtd %1,%%xmm1")
T(t_pmaxub_m,"pmaxub %1,%%xmm1")
T(t_pmaxsw_m,"pmaxsw %1,%%xmm1")
T(t_pminub_m,"pminub %1,%%xmm1")
T(t_pminsw_m,"pminsw %1,%%xmm1")
T(t_pmullw_m,"pmullw %1,%%xmm1")
T(t_pmulhw_m,"pmulhw %1,%%xmm1")
T(t_pmulhuw_m,"pmulhuw %1,%%xmm1")
T(t_pmuludq_m,"pmuludq %1,%%xmm1")
T(t_pmaddwd_m,"pmaddwd %1,%%xmm1")
T(t_psadbw_m,"psadbw %1,%%xmm1")
T(t_paddusb_m,"paddusb %1,%%xmm1")
T(t_paddusw_m,"paddusw %1,%%xmm1")
T(t_paddsb_m,"paddsb %1,%%xmm1")
T(t_paddsw_m,"paddsw %1,%%xmm1")
T(t_psubusb_m,"psubusb %1,%%xmm1")
T(t_psubusw_m,"psubusw %1,%%xmm1")
T(t_psubsb_m,"psubsb %1,%%xmm1")
T(t_psubsw_m,"psubsw %1,%%xmm1")
T(t_pavgb_m,"pavgb %1,%%xmm1")
T(t_pavgw_m,"pavgw %1,%%xmm1")
T(t_packsswb_m,"packsswb %1,%%xmm1")
T(t_packssdw_m,"packssdw %1,%%xmm1")
T(t_packuswb_m,"packuswb %1,%%xmm1")
T(t_punpcklbw_m,"punpcklbw %1,%%xmm1")
T(t_punpcklwd_m,"punpcklwd %1,%%xmm1")
T(t_punpckldq_m,"punpckldq %1,%%xmm1")
T(t_punpcklqdq_m,"punpcklqdq %1,%%xmm1")
T(t_punpckhbw_m,"punpckhbw %1,%%xmm1")
T(t_punpckhwd_m,"punpckhwd %1,%%xmm1")
T(t_punpckhdq_m,"punpckhdq %1,%%xmm1")
T(t_punpckhqdq_m,"punpckhqdq %1,%%xmm1")
T(t_psllw_m,"psllw %1,%%xmm1")
T(t_pslld_m,"pslld %1,%%xmm1")
T(t_psllq_m,"psllq %1,%%xmm1")
T(t_psrlw_m,"psrlw %1,%%xmm1")
T(t_psrld_m,"psrld %1,%%xmm1")
T(t_psrlq_m,"psrlq %1,%%xmm1")
T(t_psraw_m,"psraw %1,%%xmm1")
T(t_psrad_m,"psrad %1,%%xmm1")
T(t_addps_m,"addps %1,%%xmm1")
T(t_addpd_m,"addpd %1,%%xmm1")
T(t_subps_m,"subps %1,%%xmm1")
T(t_subpd_m,"subpd %1,%%xmm1")
T(t_mulps_m,"mulps %1,%%xmm1")
T(t_mulpd_m,"mulpd %1,%%xmm1")
T(t_divps_m,"divps %1,%%xmm1")
T(t_divpd_m,"divpd %1,%%xmm1")
T(t_minps_m,"minps %1,%%xmm1")
T(t_minpd_m,"minpd %1,%%xmm1")
T(t_maxps_m,"maxps %1,%%xmm1")
T(t_maxpd_m,"maxpd %1,%%xmm1")
T(t_sqrtps_m,"sqrtps %1,%%xmm1")
T(t_sqrtpd_m,"sqrtpd %1,%%xmm1")
T(t_andps_m,"andps %1,%%xmm1")
T(t_andpd_m,"andpd %1,%%xmm1")
T(t_andnps_m,"andnps %1,%%xmm1")
T(t_andnpd_m,"andnpd %1,%%xmm1")
T(t_orps_m,"orps %1,%%xmm1")
T(t_orpd_m,"orpd %1,%%xmm1")
T(t_xorps_m,"xorps %1,%%xmm1")
T(t_xorpd_m,"xorpd %1,%%xmm1")
T(t_unpcklps_m,"unpcklps %1,%%xmm1")
T(t_unpcklpd_m,"unpcklpd %1,%%xmm1")
T(t_unpckhps_m,"unpckhps %1,%%xmm1")
T(t_unpckhpd_m,"unpckhpd %1,%%xmm1")
T(t_cvtps2pd_m,"cvtps2pd %1,%%xmm1")
T(t_cvtpd2ps_m,"cvtpd2ps %1,%%xmm1")
T(t_cvtdq2ps_m,"cvtdq2ps %1,%%xmm1")
T(t_cvtdq2pd_m,"cvtdq2pd %1,%%xmm1")
T(t_movups_m,"movups %1,%%xmm1")
T(t_shufps_0,"shufps $0,%%xmm2,%%xmm1")
T(t_shufps_27,"shufps $27,%%xmm2,%%xmm1")
T(t_shufps_78,"shufps $78,%%xmm2,%%xmm1")
T(t_shufps_177,"shufps $177,%%xmm2,%%xmm1")
T(t_shufps_228,"shufps $228,%%xmm2,%%xmm1")
T(t_shufpd_0,"shufpd $0,%%xmm2,%%xmm1")
T(t_shufpd_1,"shufpd $1,%%xmm2,%%xmm1")
T(t_shufpd_2,"shufpd $2,%%xmm2,%%xmm1")
T(t_shufpd_3,"shufpd $3,%%xmm2,%%xmm1")
T(t_pshufd_0,"pshufd $0,%%xmm2,%%xmm1")
T(t_pshufd_27,"pshufd $27,%%xmm2,%%xmm1")
T(t_pshufd_78,"pshufd $78,%%xmm2,%%xmm1")
T(t_pshufd_228,"pshufd $228,%%xmm2,%%xmm1")
T(t_pshuflw_27,"pshuflw $27,%%xmm2,%%xmm1")
T(t_pshuflw_177,"pshuflw $177,%%xmm2,%%xmm1")
T(t_pshufhw_27,"pshufhw $27,%%xmm2,%%xmm1")
T(t_pshufhw_177,"pshufhw $177,%%xmm2,%%xmm1")
T(t_cmpps_0,"cmpps $0,%%xmm2,%%xmm1")
T(t_cmpps_1,"cmpps $1,%%xmm2,%%xmm1")
T(t_cmpps_2,"cmpps $2,%%xmm2,%%xmm1")
T(t_cmpps_3,"cmpps $3,%%xmm2,%%xmm1")
T(t_cmpps_4,"cmpps $4,%%xmm2,%%xmm1")
T(t_cmpps_5,"cmpps $5,%%xmm2,%%xmm1")
T(t_cmpps_6,"cmpps $6,%%xmm2,%%xmm1")
T(t_cmpps_7,"cmpps $7,%%xmm2,%%xmm1")
T(t_cmppd_0,"cmppd $0,%%xmm2,%%xmm1")
T(t_cmppd_1,"cmppd $1,%%xmm2,%%xmm1")
T(t_cmppd_2,"cmppd $2,%%xmm2,%%xmm1")
T(t_cmppd_3,"cmppd $3,%%xmm2,%%xmm1")
T(t_cmppd_4,"cmppd $4,%%xmm2,%%xmm1")
T(t_cmppd_5,"cmppd $5,%%xmm2,%%xmm1")
T(t_cmppd_6,"cmppd $6,%%xmm2,%%xmm1")
T(t_cmppd_7,"cmppd $7,%%xmm2,%%xmm1")
T(t_cmpss_0,"cmpss $0,%%xmm2,%%xmm1")
T(t_cmpss_1,"cmpss $1,%%xmm2,%%xmm1")
T(t_cmpss_2,"cmpss $2,%%xmm2,%%xmm1")
T(t_cmpss_3,"cmpss $3,%%xmm2,%%xmm1")
T(t_cmpss_4,"cmpss $4,%%xmm2,%%xmm1")
T(t_cmpss_5,"cmpss $5,%%xmm2,%%xmm1")
T(t_cmpss_6,"cmpss $6,%%xmm2,%%xmm1")
T(t_cmpss_7,"cmpss $7,%%xmm2,%%xmm1")
T(t_cmpsd_0,"cmpsd $0,%%xmm2,%%xmm1")
T(t_cmpsd_1,"cmpsd $1,%%xmm2,%%xmm1")
T(t_cmpsd_2,"cmpsd $2,%%xmm2,%%xmm1")
T(t_cmpsd_3,"cmpsd $3,%%xmm2,%%xmm1")
T(t_cmpsd_4,"cmpsd $4,%%xmm2,%%xmm1")
T(t_cmpsd_5,"cmpsd $5,%%xmm2,%%xmm1")
T(t_cmpsd_6,"cmpsd $6,%%xmm2,%%xmm1")
T(t_cmpsd_7,"cmpsd $7,%%xmm2,%%xmm1")
T(t_psllw_i0,"psllw $0,%%xmm1")
T(t_psllw_i1,"psllw $1,%%xmm1")
T(t_psllw_i7,"psllw $7,%%xmm1")
T(t_psllw_i15,"psllw $15,%%xmm1")
T(t_psllw_i31,"psllw $31,%%xmm1")
T(t_psllw_i63,"psllw $63,%%xmm1")
T(t_psllw_i200,"psllw $200,%%xmm1")
T(t_pslld_i0,"pslld $0,%%xmm1")
T(t_pslld_i1,"pslld $1,%%xmm1")
T(t_pslld_i7,"pslld $7,%%xmm1")
T(t_pslld_i15,"pslld $15,%%xmm1")
T(t_pslld_i31,"pslld $31,%%xmm1")
T(t_pslld_i63,"pslld $63,%%xmm1")
T(t_pslld_i200,"pslld $200,%%xmm1")
T(t_psllq_i0,"psllq $0,%%xmm1")
T(t_psllq_i1,"psllq $1,%%xmm1")
T(t_psllq_i7,"psllq $7,%%xmm1")
T(t_psllq_i15,"psllq $15,%%xmm1")
T(t_psllq_i31,"psllq $31,%%xmm1")
T(t_psllq_i63,"psllq $63,%%xmm1")
T(t_psllq_i200,"psllq $200,%%xmm1")
T(t_psrlw_i0,"psrlw $0,%%xmm1")
T(t_psrlw_i1,"psrlw $1,%%xmm1")
T(t_psrlw_i7,"psrlw $7,%%xmm1")
T(t_psrlw_i15,"psrlw $15,%%xmm1")
T(t_psrlw_i31,"psrlw $31,%%xmm1")
T(t_psrlw_i63,"psrlw $63,%%xmm1")
T(t_psrlw_i200,"psrlw $200,%%xmm1")
T(t_psrld_i0,"psrld $0,%%xmm1")
T(t_psrld_i1,"psrld $1,%%xmm1")
T(t_psrld_i7,"psrld $7,%%xmm1")
T(t_psrld_i15,"psrld $15,%%xmm1")
T(t_psrld_i31,"psrld $31,%%xmm1")
T(t_psrld_i63,"psrld $63,%%xmm1")
T(t_psrld_i200,"psrld $200,%%xmm1")
T(t_psrlq_i0,"psrlq $0,%%xmm1")
T(t_psrlq_i1,"psrlq $1,%%xmm1")
T(t_psrlq_i7,"psrlq $7,%%xmm1")
T(t_psrlq_i15,"psrlq $15,%%xmm1")
T(t_psrlq_i31,"psrlq $31,%%xmm1")
T(t_psrlq_i63,"psrlq $63,%%xmm1")
T(t_psrlq_i200,"psrlq $200,%%xmm1")
T(t_psraw_i0,"psraw $0,%%xmm1")
T(t_psraw_i1,"psraw $1,%%xmm1")
T(t_psraw_i7,"psraw $7,%%xmm1")
T(t_psraw_i15,"psraw $15,%%xmm1")
T(t_psraw_i31,"psraw $31,%%xmm1")
T(t_psraw_i63,"psraw $63,%%xmm1")
T(t_psraw_i200,"psraw $200,%%xmm1")
T(t_psrad_i0,"psrad $0,%%xmm1")
T(t_psrad_i1,"psrad $1,%%xmm1")
T(t_psrad_i7,"psrad $7,%%xmm1")
T(t_psrad_i15,"psrad $15,%%xmm1")
T(t_psrad_i31,"psrad $31,%%xmm1")
T(t_psrad_i63,"psrad $63,%%xmm1")
T(t_psrad_i200,"psrad $200,%%xmm1")
T(t_pslldq_i0,"pslldq $0,%%xmm1")
T(t_pslldq_i1,"pslldq $1,%%xmm1")
T(t_pslldq_i7,"pslldq $7,%%xmm1")
T(t_pslldq_i15,"pslldq $15,%%xmm1")
T(t_pslldq_i31,"pslldq $31,%%xmm1")
T(t_pslldq_i63,"pslldq $63,%%xmm1")
T(t_pslldq_i200,"pslldq $200,%%xmm1")
T(t_psrldq_i0,"psrldq $0,%%xmm1")
T(t_psrldq_i1,"psrldq $1,%%xmm1")
T(t_psrldq_i7,"psrldq $7,%%xmm1")
T(t_psrldq_i15,"psrldq $15,%%xmm1")
T(t_psrldq_i31,"psrldq $31,%%xmm1")
T(t_psrldq_i63,"psrldq $63,%%xmm1")
T(t_psrldq_i200,"psrldq $200,%%xmm1")
G(t_ucomiss,"ucomiss %%xmm2,%%xmm1\n\tpushfq\n\tpopq %%rdx\n\tandl $0x8d5,%%edx")
G(t_ucomisd,"ucomisd %%xmm2,%%xmm1\n\tpushfq\n\tpopq %%rdx\n\tandl $0x8d5,%%edx")
G(t_comiss,"comiss %%xmm2,%%xmm1\n\tpushfq\n\tpopq %%rdx\n\tandl $0x8d5,%%edx")
G(t_comisd,"comisd %%xmm2,%%xmm1\n\tpushfq\n\tpopq %%rdx\n\tandl $0x8d5,%%edx")
G(t_to_cvtsi2sdq,"cvtsi2sdq %%rax,%%xmm1")
G(t_to_cvtsi2sdl,"cvtsi2sdl %%eax,%%xmm1")
G(t_to_cvtsi2ssq,"cvtsi2ssq %%rax,%%xmm1")
G(t_to_cvtsi2ssl,"cvtsi2ssl %%eax,%%xmm1")
G(t_to_movd,"movd %%eax,%%xmm1")
G(t_to_movq,"movq %%rax,%%xmm1")
G(t_cvttss2si_l,"cvttss2si %%xmm1,%%eax")
G(t_cvttss2si_q,"cvttss2si %%xmm1,%%rax")
G(t_cvttsd2si_l,"cvttsd2si %%xmm1,%%eax")
G(t_cvttsd2si_q,"cvttsd2si %%xmm1,%%rax")
G(t_cvtss2si_l,"cvtss2si %%xmm1,%%eax")
G(t_cvtss2si_q,"cvtss2si %%xmm1,%%rax")
G(t_cvtsd2si_l,"cvtsd2si %%xmm1,%%eax")
G(t_cvtsd2si_q,"cvtsd2si %%xmm1,%%rax")
G(t_pmovmskb,"pmovmskb %%xmm1,%%eax")
G(t_movmskps,"movmskps %%xmm1,%%eax")
G(t_movmskpd,"movmskpd %%xmm1,%%eax")
G(t_pextrw,"pextrw $5,%%xmm1,%%eax")
G(t_pinsrw,"pinsrw $3,%%eax,%%xmm1")
G(t_bsf,"movl $7,%%edx\n\torq $1,%%rax\n\tbsfq %%rax,%%rdx")
G(t_bsr,"orq $1,%%rax\n\tbsrq %%rax,%%rdx")
G(t_bswap,"bswapq %%rax\n\tmovq %%rax,%%rdx\n\tbswapl %%edx")
G(t_mul8,"mulb %%ah\n\tmovl %%eax,%%edx")
G(t_ahbh,"movq %%rax,%%rdx\n\taddb %%ah,%%dl\n\txorb %%dl,%%ah\n\tsubb %%dh,%%al")
G(t_adc,"movq %%rax,%%rdx\n\taddq %%rax,%%rax\n\tadcq $5,%%rdx\n\tsbbl %%eax,%%edx\n\tadcw $9,%%ax")
G(t_bts,"movl %%eax,%%edx\n\tandl $63,%%edx\n\tbtsq %%rdx,%%rax\n\tsetc %%dl\n\tbtcl $4,%%eax\n\tsetc %%dh")
G(t_shld,"movq %%rax,%%rdx\n\trolq $9,%%rdx\n\tshldq $13,%%rdx,%%rax\n\tshrdl $5,%%eax,%%edx")
G(t_xadd,"movq $3,%%rdx\n\txaddq %%rdx,%%rax\n\tcmpxchgq %%rdx,%%rdx")
int main(void){for(int i=0;i<N;i++){A[i].a=val();A[i].b=val();B[i].a=val();B[i].b=val();if(i%5==0)B[i].a&=63,B[i].b=0;}
t_paddb();
t_paddw();
t_paddd();
t_paddq();
t_psubb();
t_psubw();
t_psubd();
t_psubq();
t_pand();
t_por();
t_pxor();
t_pandn();
t_pcmpeqb();
t_pcmpeqw();
t_pcmpeqd();
t_pcmpgtb();
t_pcmpgtw();
t_pcmpgtd();
t_pmaxub();
t_pmaxsw();
t_pminub();
t_pminsw();
t_pmullw();
t_pmulhw();
t_pmulhuw();
t_pmuludq();
t_pmaddwd();
t_psadbw();
t_paddusb();
t_paddusw();
t_paddsb();
t_paddsw();
t_psubusb();
t_psubusw();
t_psubsb();
t_psubsw();
t_pavgb();
t_pavgw();
t_packsswb();
t_packssdw();
t_packuswb();
t_punpcklbw();
t_punpcklwd();
t_punpckldq();
t_punpcklqdq();
t_punpckhbw();
t_punpckhwd();
t_punpckhdq();
t_punpckhqdq();
t_psllw();
t_pslld();
t_psllq();
t_psrlw();
t_psrld();
t_psrlq();
t_psraw();
t_psrad();
t_addps();
t_addpd();
t_subps();
t_subpd();
t_mulps();
t_mulpd();
t_divps();
t_divpd();
t_minps();
t_minpd();
t_maxps();
t_maxpd();
t_sqrtps();
t_sqrtpd();
t_andps();
t_andpd();
t_andnps();
t_andnpd();
t_orps();
t_orpd();
t_xorps();
t_xorpd();
t_unpcklps();
t_unpcklpd();
t_unpckhps();
t_unpckhpd();
t_addss();
t_addsd();
t_subss();
t_subsd();
t_mulss();
t_mulsd();
t_divss();
t_divsd();
t_minss();
t_minsd();
t_maxss();
t_maxsd();
t_sqrtss();
t_sqrtsd();
t_cvtss2sd();
t_cvtsd2ss();
t_cvtps2pd();
t_cvtpd2ps();
t_cvtdq2ps();
t_cvtdq2pd();
t_cvtps2dq();
t_cvttps2dq();
t_cvtpd2dq();
t_cvttpd2dq();
t_movss();
t_movsd();
t_movhlps();
t_movlhps();
t_movups();
t_paddb_m();
t_paddw_m();
t_paddd_m();
t_paddq_m();
t_psubb_m();
t_psubw_m();
t_psubd_m();
t_psubq_m();
t_pand_m();
t_por_m();
t_pxor_m();
t_pandn_m();
t_pcmpeqb_m();
t_pcmpeqw_m();
t_pcmpeqd_m();
t_pcmpgtb_m();
t_pcmpgtw_m();
t_pcmpgtd_m();
t_pmaxub_m();
t_pmaxsw_m();
t_pminub_m();
t_pminsw_m();
t_pmullw_m();
t_pmulhw_m();
t_pmulhuw_m();
t_pmuludq_m();
t_pmaddwd_m();
t_psadbw_m();
t_paddusb_m();
t_paddusw_m();
t_paddsb_m();
t_paddsw_m();
t_psubusb_m();
t_psubusw_m();
t_psubsb_m();
t_psubsw_m();
t_pavgb_m();
t_pavgw_m();
t_packsswb_m();
t_packssdw_m();
t_packuswb_m();
t_punpcklbw_m();
t_punpcklwd_m();
t_punpckldq_m();
t_punpcklqdq_m();
t_punpckhbw_m();
t_punpckhwd_m();
t_punpckhdq_m();
t_punpckhqdq_m();
t_psllw_m();
t_pslld_m();
t_psllq_m();
t_psrlw_m();
t_psrld_m();
t_psrlq_m();
t_psraw_m();
t_psrad_m();
t_addps_m();
t_addpd_m();
t_subps_m();
t_subpd_m();
t_mulps_m();
t_mulpd_m();
t_divps_m();
t_divpd_m();
t_minps_m();
t_minpd_m();
t_maxps_m();
t_maxpd_m();
t_sqrtps_m();
t_sqrtpd_m();
t_andps_m();
t_andpd_m();
t_andnps_m();
t_andnpd_m();
t_orps_m();
t_orpd_m();
t_xorps_m();
t_xorpd_m();
t_unpcklps_m();
t_unpcklpd_m();
t_unpckhps_m();
t_unpckhpd_m();
t_cvtps2pd_m();
t_cvtpd2ps_m();
t_cvtdq2ps_m();
t_cvtdq2pd_m();
t_movups_m();
t_shufps_0();
t_shufps_27();
t_shufps_78();
t_shufps_177();
t_shufps_228();
t_shufpd_0();
t_shufpd_1();
t_shufpd_2();
t_shufpd_3();
t_pshufd_0();
t_pshufd_27();
t_pshufd_78();
t_pshufd_228();
t_pshuflw_27();
t_pshuflw_177();
t_pshufhw_27();
t_pshufhw_177();
t_cmpps_0();
t_cmpps_1();
t_cmpps_2();
t_cmpps_3();
t_cmpps_4();
t_cmpps_5();
t_cmpps_6();
t_cmpps_7();
t_cmppd_0();
t_cmppd_1();
t_cmppd_2();
t_cmppd_3();
t_cmppd_4();
t_cmppd_5();
t_cmppd_6();
t_cmppd_7();
t_cmpss_0();
t_cmpss_1();
t_cmpss_2();
t_cmpss_3();
t_cmpss_4();
t_cmpss_5();
t_cmpss_6();
t_cmpss_7();
t_cmpsd_0();
t_cmpsd_1();
t_cmpsd_2();
t_cmpsd_3();
t_cmpsd_4();
t_cmpsd_5();
t_cmpsd_6();
t_cmpsd_7();
t_psllw_i0();
t_psllw_i1();
t_psllw_i7();
t_psllw_i15();
t_psllw_i31();
t_psllw_i63();
t_psllw_i200();
t_pslld_i0();
t_pslld_i1();
t_pslld_i7();
t_pslld_i15();
t_pslld_i31();
t_pslld_i63();
t_pslld_i200();
t_psllq_i0();
t_psllq_i1();
t_psllq_i7();
t_psllq_i15();
t_psllq_i31();
t_psllq_i63();
t_psllq_i200();
t_psrlw_i0();
t_psrlw_i1();
t_psrlw_i7();
t_psrlw_i15();
t_psrlw_i31();
t_psrlw_i63();
t_psrlw_i200();
t_psrld_i0();
t_psrld_i1();
t_psrld_i7();
t_psrld_i15();
t_psrld_i31();
t_psrld_i63();
t_psrld_i200();
t_psrlq_i0();
t_psrlq_i1();
t_psrlq_i7();
t_psrlq_i15();
t_psrlq_i31();
t_psrlq_i63();
t_psrlq_i200();
t_psraw_i0();
t_psraw_i1();
t_psraw_i7();
t_psraw_i15();
t_psraw_i31();
t_psraw_i63();
t_psraw_i200();
t_psrad_i0();
t_psrad_i1();
t_psrad_i7();
t_psrad_i15();
t_psrad_i31();
t_psrad_i63();
t_psrad_i200();
t_pslldq_i0();
t_pslldq_i1();
t_pslldq_i7();
t_pslldq_i15();
t_pslldq_i31();
t_pslldq_i63();
t_pslldq_i200();
t_psrldq_i0();
t_psrldq_i1();
t_psrldq_i7();
t_psrldq_i15();
t_psrldq_i31();
t_psrldq_i63();
t_psrldq_i200();
t_ucomiss();
t_ucomisd();
t_comiss();
t_comisd();
t_to_cvtsi2sdq();
t_to_cvtsi2sdl();
t_to_cvtsi2ssq();
t_to_cvtsi2ssl();
t_to_movd();
t_to_movq();
t_cvttss2si_l();
t_cvttss2si_q();
t_cvttsd2si_l();
t_cvttsd2si_q();
t_cvtss2si_l();
t_cvtss2si_q();
t_cvtsd2si_l();
t_cvtsd2si_q();
t_pmovmskb();
t_movmskps();
t_movmskpd();
t_pextrw();
t_pinsrw();
t_bsf();
t_bsr();
t_bswap();
t_mul8();
t_ahbh();
t_adc();
t_bts();
t_shld();
t_xadd();
return 0;}
