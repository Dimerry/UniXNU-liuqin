#ifndef LIUQIN_MIC_NS_H
#define LIUQIN_MIC_NS_H
/* liuqin 48 kHz microphone. 512-sample sine-window overlap-add.
 * One stream, immediately before the HAL duplicates mono to the input channels.
 * No allocations, locks or diagnostics in the sample path. */
#include <stdint.h>
#include <math.h>
#include <string.h>
enum { NS_N=512, NS_H=256 };
static struct {
	float in[NS_N], re[NS_N], im[NS_N], window[NS_N], cosv[NS_H], sinv[NS_H];
	float noise[NS_H+1], power[NS_H+1], gain[NS_H+1], wanted[NS_H+1];
	float tail[NS_H], ready[NS_H];
	unsigned pos, blocks;
	double input2, output2;
	unsigned clips;
} ns;

static void ns_begin(void)
{
	memset(&ns,0,sizeof(ns));
	for (unsigned i=0;i<NS_N;i++) {
		ns.window[i]=sinf(3.14159265359f*(i+0.5f)/NS_N);
		if (i<NS_H) {
			ns.cosv[i]=cosf(6.28318530718f*i/NS_N);
			ns.sinv[i]=sinf(6.28318530718f*i/NS_N);
		}
	}
	for (unsigned k=0;k<=NS_H;k++) {
		ns.noise[k]=45.f*45.f*NS_H;
		ns.gain[k]=0.2f;
	}
}

static void ns_fft(int inverse)
{
	for (unsigned i=1,j=0;i<NS_N;i++) {
		unsigned bit=NS_H;
		while (j&bit) { j^=bit; bit>>=1; }
		j^=bit;
		if (i<j) {
			float x=ns.re[i], y=ns.im[i];
			ns.re[i]=ns.re[j]; ns.im[i]=ns.im[j];
			ns.re[j]=x; ns.im[j]=y;
		}
	}
	for (unsigned span=2;span<=NS_N;span*=2) {
		unsigned half=span/2;
		for (unsigned base=0;base<NS_N;base+=span) {
			for (unsigned k=0;k<half;k++) {
				unsigned t=k*(NS_N/span), a=base+k, b=a+half;
				float c=ns.cosv[t], s=inverse?ns.sinv[t]:-ns.sinv[t];
				float x=c*ns.re[b]-s*ns.im[b], y=s*ns.re[b]+c*ns.im[b];
				ns.re[b]=ns.re[a]-x; ns.im[b]=ns.im[a]-y;
				ns.re[a]+=x; ns.im[a]+=y;
			}
		}
	}
}

static void ns_block(void)
{
	float total=0;
	for (unsigned i=0;i<NS_N;i++) {
		ns.re[i]=ns.in[i]*ns.window[i]; ns.im[i]=0;
		total+=ns.re[i]*ns.re[i];
	}
	ns_fft(0);
	if (total>4*NS_H) ns.blocks++;
	for (unsigned k=0;k<=NS_H;k++) {
		float p=ns.re[k]*ns.re[k]+ns.im[k]*ns.im[k];
		float n=ns.noise[k];
		ns.power[k]+=0.28f*(p-ns.power[k]);
		/* Avoid learning startup zero-fill or allowing speech peaks to set the floor. */
		if (total>4*NS_H) {
			float target=fminf(p,3.f*n);
			float alpha=ns.blocks<=16?0.14f:(ns.power[k]<2.6f*n?0.028f:0.0009f);
			n=fmaxf(4.f*NS_H,n+alpha*(target-n));
			ns.noise[k]=n;
		}
		float ratio=ns.power[k]/n;
		float voice=fminf(1.f,fmaxf(0.f,(ratio-1.25f)*0.32f));
		float floor=k<48?0.16f:0.10f;
		ns.wanted[k]=floor+(1.f-floor)*voice;
	}
	for (unsigned k=0;k<=NS_H;k++) {
		float g=0.6f*ns.wanted[k]+0.2f*(ns.wanted[k?k-1:0]+ns.wanted[k<NS_H?k+1:k]);
		/* Fast voice onset, slower release. Retain some ambience in pauses. */
		ns.gain[k]+=(g>ns.gain[k]?0.78f:0.13f)*(g-ns.gain[k]);
		g=ns.gain[k];
		if (k==0) g*=0.12f;
		if (k==1) g*=0.65f;
		if (k>72) g*=fmaxf(0.16f,1.f-(k-72)*0.021f);
		ns.re[k]*=g; ns.im[k]*=g;
		if (k && k<NS_H) { ns.re[NS_N-k]=ns.re[k]; ns.im[NS_N-k]=-ns.im[k]; }
	}
	ns_fft(1);
	for (unsigned i=0;i<NS_H;i++) {
		ns.ready[i]=ns.tail[i]+ns.re[i]*ns.window[i]/NS_N;
		ns.tail[i]=ns.re[NS_H+i]*ns.window[NS_H+i]/NS_N;
		ns.in[i]=ns.in[NS_H+i];
	}
}

static void ns_process(int16_t *pcm,unsigned count)
{
	for (unsigned i=0;i<count;i++) {
		float v=pcm[i], y=ns.ready[ns.pos];
		ns.input2+=v*v; ns.output2+=y*y;
		ns.in[NS_H+ns.pos]=v;
		if (y>32767.f || y< -32768.f) ns.clips++;
		y=fmaxf(-32768.f,fminf(32767.f,y));
		pcm[i]=(int16_t)(y>=0?y+0.5f:y-0.5f);
		if (++ns.pos==NS_H) { ns_block(); ns.pos=0; }
	}
}

#endif
