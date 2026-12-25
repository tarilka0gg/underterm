/* Made by keeper/mkwidth.py from the data of Unicode 17.0: not to be changed by hand. */
// The cells a character takes: 0, 1 or 2, as the keeper counts.
export const unicode = '17.0';

// all that do not take one: how far on from the last, how many more, then '.' for none and ':' for two
const list = 'lc,33.7o,6.7c,18.2.2,1.2,1.2.21,a.2.1b,k.h.2u,6.3,5.3,1.2,3.10.v,q.2k,a.1n,8.a.p,3.2,8.2,2.2,4.18,2.1o,8.17,n.2,v.1k.2.5,7.5.4,6.b,1.u.1n.5,3.9.l,1.r.3,1.1m.5,1.5,1.3,2.4.v,1.4.c,1.1m.5,4.2,1.5.l,1.n,5.2.1n.3.2,3.9.8,1.c,1.v.1q.d.1f.4.1k.2,2.6,2.2,3.8,1.c,1.u.1n.3.7.6,1.l,1.t,1.1m,1.5,3.9.l,1.u.21.8,2.2.2j.3,6.d,7.2r.3,8.c,6.22,1.s.2.2.1k,d.2,4.2,1.6,a.2,z.a.2v,3.2,5.2,1.3,1.q,1.5,2.h,3.e.3,1.7.g.2r,2n:1,4f.9q,2.qb,2.u,1.v,1.v,1.1t,1.2,6.9.3,a.a.1a,4.3a,1.z.3b,2.5,1.a.7,2.64,1.3.1n.2,6.2.2.3,7.7,9.3.1d,19.3,b.l,3.1d.2,4.2.6.15,8.d,1.x,3.3,1.2,2.1l.2,1.4.2,2.1n,7.3,1.49,2.2,c.2,6.5.7.4,1.5j,1r.ek,4.r,4.1e,4.2,9.2p,w.fe,1:e,1:5b,3:4:3:ei,1:m,1:r,7:h,b:18:b,5:4:e:9,1:i,1:6,1:9:6:m:8,1:2:5:3:8:5,1:t:10:2:5,2:2:1q,2:p:f:nw,1:1g:5:be,2.3y.2p,v.3l,p:2,2g:d,5x:r,1l:1,3.1,g:3,2d:3,1.1,2s:6,16:2,1e:1.1,15:2,2d:a,1b:2,mlo:4,1i:bt,3.2,9.x,1.29,1.7l.4.5.q,1.6.48,1.r,h.e.13,7.q,a.f,s:4,2.1d.3,3.3,1.14.1w,5.3,1.3,1.d.9.1c.1g.2,2.3,1.6,1.2.17,1.9.6n.3.5.j,8mb:d,m.5,1c.6it,e7:v.ki,f.1,9:7,f.1,y:2,i:2,3:44.2,2n:1s.1s,6:ev.6b.46,4.1af,2.2,1.6,3.15,2.5.4m,1.fy,3.1u,4.8u,1.26,5.1z,a.1e,3.3g.1j,e.16.3,1.b,2.1e,3.3,1.8.1q,2.11,4.2,7.1r.d,1.1h,8.b,3.3.2o,2.3.2,1.7.3.4e.4,7.m,1.1m,1.4.12,6.4,4.1z,5.e.2.2.f,1.2e,7.3,2.2.o.2d,5.2.5,1.2,1.6n,3.7,1.2,1.s,1.2e,7.3.2,1.2z.2.3,5.2.2u.2.3,3.2,4.78,8.2,1.75,1.2.5.41,3.3,1.5.x,9.15,5.3,3.9.a,5.3,2.1b,c.2,1.5j.2,2.2.5m,6.2,5.2.2b,l.3,6.2,1.2,1.3f,5.4.2,1.2,6.2.21,1.4.2.9o,1.c,1.1h,4.6.2.o.44m.7,e.8uh,b.4,2.1xd,4.1o,6.t5.1s,3.26,3:1.c,6:a,5p1:16,v:2q,36:6pq,3:2,6:2,1:2,82:g:u,2:3:f,3:9,az:1wi,1.2,3.3ml,19.3,m.f5,2.a,f.3,6.v,3.45,2.58,2e:a,m:1ai,1i.5,1d.9.f.n,4.2,e.11t,6.2,g.3,6.2,1.2,4.2t.4h,6.ag.1q,3.e5,3.73,1.6s.3.8,1.6.d7,6.32,6.1bu:5n:5b:3,9:2u,2:e,17:5,8:8,1:f,5:4b,w:d,8:2,1x:2,l:d,16:5,4:d,g:4:4,1y:2:2,56:3,1q:e,3:2,n:j:r,1:e:2f,2c:1d,1x:7:4,2:3,3:4,3:c,1:8,8:6c,b:5:7w,1a:2,9:2,54:35,c:4,a:4,1k:2:5,f:3,b:5,9:zs,1ekd:3,1ekd:e1ok.v,2n.3l,6n.';
const low = new Uint8Array(0x20000).fill(1), high = [];
low.fill(0, 0, 32).fill(0, 0x7f, 0xa0);
let at = 0;
for (const [, on, more, two] of list.matchAll(/([0-9a-z]+)(?:,([0-9a-z]+))?([.:])/g)) {
	const from = at + parseInt(on, 36), w = two === ':' ? 2 : 0;
	at = from + (more ? parseInt(more, 36) : 0);
	if (from < low.length)
		low.fill(w, from, at + 1);
	else
		high.push([from, at, w]);
}

export function width(cp) {
	if (cp < low.length)
		return low[cp];
	for (const [a, b, w] of high)
		if (cp >= a && cp <= b)
			return w;
	return 1;
}
