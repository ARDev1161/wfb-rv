// wfb_video: camera -> ISP (rkaiq) -> VI -> VENC (H.265/H.264 CBR) -> RTP/UDP (-> wfb_tx)
//
//   wfb_video [-e h265|h264] [-w 1280] [-h 720] [-f 30] [-b 4000] [-g 30]
//             [-d 127.0.0.1] [-p 5602] [-m 1400] [-a /oem/usr/share/iqfiles]
//             [-o /tmp/out.h265] [-c frames]
//
//             [-x] [-y] [-r]     mirror / flip / rotate 180 (VI channel bMirror/bFlip;
//                                rk_aiq_uapi2_setMirrorFlip returned OK but had no effect)
//
//   adaptive link (abr.h): -F fb_port -C wfb_tx_control_port -P "mcs:k:n:kbps:snr,..."
//             [-B 20] [-G long|short] [-S stbc] [-L ldpc]   radio settings kept while MCS changes
//             The encoder starts at the first (failsafe) profile; -b is ignored.
//
// RTP: H.264 RFC 6184 (single NAL / FU-A, PT 96), H.265 RFC 7798 (single NAL / FU, PT 97).
// -p 0 disables UDP output; -o writes the raw Annex-B stream to a file.
// Based on rockit media/samples/simple_test/simple_vi_bind_venc_rtsp.c (RV1106 SDK).

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <rk_aiq_user_api2_camgroup.h>
#include <rk_aiq_user_api2_imgproc.h>
#include <rk_aiq_user_api2_sysctl.h>

#include "rk_debug.h"
#include "rk_defines.h"
#include "rk_mpi_mb.h"
#include "rk_mpi_sys.h"
#include "rk_mpi_venc.h"
#include "rk_mpi_vi.h"

#include "abr.h"

static volatile bool quit;
static void on_signal(int sig) { (void)sig; quit = true; }

static struct {
	RK_CODEC_ID_E codec;
	int w, h, fps, kbps, gop, mtu, frames;
	const char *dst, *iq, *out;
	int port;
	bool mirror, flip;
	int fb_port, txctl_port, bw, stbc;   // adaptive link
	bool ldpc, short_gi;
	const char *profiles;
} cfg = {RK_VIDEO_ID_HEVC, 1280, 720, 30, 4000, 30, 1400, -1, "127.0.0.1", "/oem/usr/share/iqfiles", NULL, 5602,
         false, false, 0, 0, 20, 1, true, false, NULL};

static uint64_t now_us(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* ---------------- ISP ---------------- */

static rk_aiq_sys_ctx_t *aiq;

static int isp_start(const char *iq_dir) {
	rk_aiq_static_info_t info;
	setenv("HDR_MODE", "0", 1);
	if (rk_aiq_uapi2_sysctl_enumStaticMetas(0, &info)) {
		fprintf(stderr, "isp: no sensor\n");
		return -1;
	}
	fprintf(stderr, "isp: sensor %s, iq %s\n", info.sensor_info.sensor_name, iq_dir);
	aiq = rk_aiq_uapi2_sysctl_init(info.sensor_info.sensor_name, iq_dir, NULL, NULL);
	if (!aiq) return -1;
	if (rk_aiq_uapi2_sysctl_prepare(aiq, 0, 0, RK_AIQ_WORKING_MODE_NORMAL)) return -1;
	if (rk_aiq_uapi2_sysctl_start(aiq)) return -1;
	return 0;
}

static void isp_stop(void) {
	if (!aiq) return;
	rk_aiq_uapi2_sysctl_stop(aiq, false);
	rk_aiq_uapi2_sysctl_deinit(aiq);
	aiq = NULL;
}

/* ---------------- VI / VENC ---------------- */

static int vi_start(void) {
	VI_DEV_ATTR_S dev;
	VI_DEV_BIND_PIPE_S pipe;
	VI_CHN_ATTR_S chn;
	memset(&dev, 0, sizeof(dev));
	memset(&pipe, 0, sizeof(pipe));
	if (RK_MPI_VI_GetDevAttr(0, &dev) == RK_ERR_VI_NOT_CONFIG && RK_MPI_VI_SetDevAttr(0, &dev))
		return -1;
	if (RK_MPI_VI_GetDevIsEnable(0) != RK_SUCCESS) {
		if (RK_MPI_VI_EnableDev(0)) return -1;
		pipe.u32Num = 1;
		pipe.PipeId[0] = 0;
		if (RK_MPI_VI_SetDevBindPipe(0, &pipe)) return -1;
	}
	memset(&chn, 0, sizeof(chn));
	chn.stIspOpt.u32BufCount = 2;
	chn.stIspOpt.enMemoryType = VI_V4L2_MEMORY_TYPE_DMABUF;
	chn.stSize.u32Width = cfg.w;
	chn.stSize.u32Height = cfg.h;
	chn.enPixelFormat = RK_FMT_YUV420SP;
	chn.enCompressMode = COMPRESS_MODE_NONE;
	chn.u32Depth = 0;
	chn.stFrameRate.s32SrcFrameRate = -1;
	chn.stFrameRate.s32DstFrameRate = -1;
	chn.bMirror = cfg.mirror ? RK_TRUE : RK_FALSE;
	chn.bFlip = cfg.flip ? RK_TRUE : RK_FALSE;
	if (RK_MPI_VI_SetChnAttr(0, 0, &chn) || RK_MPI_VI_EnableChn(0, 0)) return -1;
	return 0;
}

static int venc_start(void) {
	VENC_CHN_ATTR_S a;
	VENC_RECV_PIC_PARAM_S recv;
	VENC_H264_CBR_S *cbr;
	memset(&a, 0, sizeof(a));
	if (cfg.codec == RK_VIDEO_ID_AVC) {
		a.stRcAttr.enRcMode = VENC_RC_MODE_H264CBR;
		cbr = &a.stRcAttr.stH264Cbr;
		a.stVencAttr.u32Profile = H264E_PROFILE_HIGH;
	} else {
		a.stRcAttr.enRcMode = VENC_RC_MODE_H265CBR;
		cbr = &a.stRcAttr.stH265Cbr;
	}
	cbr->u32Gop = cfg.gop;
	cbr->u32BitRate = cfg.kbps;
	cbr->u32SrcFrameRateNum = cfg.fps;
	cbr->u32SrcFrameRateDen = 1;
	cbr->fr32DstFrameRateNum = cfg.fps;
	cbr->fr32DstFrameRateDen = 1;
	cbr->u32StatTime = 1;
	a.stVencAttr.enType = cfg.codec;
	a.stVencAttr.enPixelFormat = RK_FMT_YUV420SP;
	a.stVencAttr.u32PicWidth = cfg.w;
	a.stVencAttr.u32PicHeight = cfg.h;
	a.stVencAttr.u32VirWidth = cfg.w;
	a.stVencAttr.u32VirHeight = cfg.h;
	a.stVencAttr.u32StreamBufCnt = 2;
	a.stVencAttr.u32BufSize = cfg.w * cfg.h / 2;
	a.stVencAttr.enMirror = MIRROR_NONE;
	if (RK_MPI_VENC_CreateChn(0, &a)) return -1;
	memset(&recv, 0, sizeof(recv));
	recv.s32RecvPicNum = -1;
	return RK_MPI_VENC_StartRecvFrame(0, &recv);
}

static void venc_set_bitrate(int kbps) {
	VENC_CHN_ATTR_S a;
	if (RK_MPI_VENC_GetChnAttr(0, &a) != RK_SUCCESS) return;
	if (a.stRcAttr.enRcMode == VENC_RC_MODE_H264CBR) a.stRcAttr.stH264Cbr.u32BitRate = kbps;
	else a.stRcAttr.stH265Cbr.u32BitRate = kbps;
	if (RK_MPI_VENC_SetChnAttr(0, &a) != RK_SUCCESS) fprintf(stderr, "venc: set bitrate %d failed\n", kbps);
	else { cfg.kbps = kbps; fprintf(stderr, "venc: bitrate %d kbps\n", kbps); }
}

static void venc_request_idr(void) {
	RK_MPI_VENC_RequestIDR(0, RK_TRUE);
}

/* ---------------- RTP ---------------- */

static int sock = -1;
static struct sockaddr_in dst;
static uint16_t rtp_seq;
static uint32_t rtp_ssrc;
static uint8_t pkt[2048];
static unsigned long tx_pkts, tx_bytes, tx_err;

static void rtp_send(const uint8_t *hdr, size_t hlen, const uint8_t *data, size_t len,
                     uint32_t ts, bool marker) {
	uint8_t *p = pkt;
	p[0] = 0x80;
	p[1] = (marker ? 0x80 : 0) | (cfg.codec == RK_VIDEO_ID_AVC ? 96 : 97);
	p[2] = rtp_seq >> 8;
	p[3] = rtp_seq & 0xff;
	p[4] = ts >> 24; p[5] = ts >> 16; p[6] = ts >> 8; p[7] = ts;
	p[8] = rtp_ssrc >> 24; p[9] = rtp_ssrc >> 16; p[10] = rtp_ssrc >> 8; p[11] = rtp_ssrc;
	if (hlen) memcpy(p + 12, hdr, hlen);
	memcpy(p + 12 + hlen, data, len);
	rtp_seq++;
	if (sendto(sock, pkt, 12 + hlen + len, 0, (struct sockaddr *)&dst, sizeof(dst)) < 0)
		tx_err++;
	else {
		tx_pkts++;
		tx_bytes += 12 + hlen + len;
	}
}

// one NAL unit (no start code)
static void rtp_nal(const uint8_t *nal, size_t len, uint32_t ts, bool last) {
	size_t max = cfg.mtu - 12;
	if (len <= max) {
		rtp_send(NULL, 0, nal, len, ts, last);
		return;
	}
	uint8_t fu[3];
	size_t hlen, nhdr;
	if (cfg.codec == RK_VIDEO_ID_AVC) {                // FU-A
		nhdr = 1;
		fu[0] = (nal[0] & 0xe0) | 28;
		fu[1] = nal[0] & 0x1f;
		hlen = 2;
	} else {                                           // H.265 FU, type 49
		nhdr = 2;
		uint8_t type = (nal[0] >> 1) & 0x3f;
		fu[0] = (nal[0] & 0x81) | (49 << 1);
		fu[1] = nal[1];
		fu[2] = type;
		hlen = 3;
	}
	uint8_t *fuh = &fu[hlen - 1];
	uint8_t base = *fuh;
	const uint8_t *p = nal + nhdr;
	size_t rem = len - nhdr, chunk = max - hlen;
	bool first = true;
	while (rem) {
		size_t n = rem < chunk ? rem : chunk;
		*fuh = base | (first ? 0x80 : 0) | (n == rem ? 0x40 : 0);
		rtp_send(fu, hlen, p, n, ts, last && n == rem);
		p += n;
		rem -= n;
		first = false;
	}
}

// Annex-B buffer -> NAL units
static void rtp_frame(const uint8_t *b, size_t len, uint32_t ts) {
	size_t i = 0, start = (size_t)-1;
	while (i + 3 <= len) {
		if (b[i] == 0 && b[i + 1] == 0 && (b[i + 2] == 1 || (i + 3 < len && b[i + 2] == 0 && b[i + 3] == 1))) {
			size_t sc = b[i + 2] == 1 ? 3 : 4;
			if (start != (size_t)-1) {
				size_t end = i;
				while (end > start && b[end - 1] == 0) end--;   // trailing zero bytes
				rtp_nal(b + start, end - start, ts, false);
			}
			i += sc;
			start = i;
		} else {
			i++;
		}
	}
	if (start != (size_t)-1 && start < len) rtp_nal(b + start, len - start, ts, true);
}

/* ---------------- main loop ---------------- */

// Current TX power index of the 8812 (svpcom driver keeps it in this module parameter, also
// when changed at runtime with `iw ... set txpower fixed -N00`); -1 if not available.
static int txpwr_idx(void) {
	FILE *f = fopen("/sys/module/8812au/parameters/rtw_tx_pwr_idx_override", "r");
	int v = -1;
	if (f) {
		if (fscanf(f, "%d", &v) != 1) v = -1;
		fclose(f);
	}
	return v;
}

static void *stream_loop(void *arg) {
	(void)arg;
	FILE *f = cfg.out ? fopen(cfg.out, "wb") : NULL;
	VENC_STREAM_S s;
	VENC_PACK_S pack;
	int n = 0;
	uint64_t t0 = now_us(), last_log = t0, bytes = 0;
	memset(&s, 0, sizeof(s));
	s.pstPack = &pack;
	if (cfg.out && !f) fprintf(stderr, "cannot open %s\n", cfg.out);
	while (!quit) {
		if (RK_MPI_VENC_GetStream(0, &s, 200) != RK_SUCCESS) continue;
		const uint8_t *data = RK_MPI_MB_Handle2VirAddr(pack.pMbBlk);
		uint32_t ts = (uint32_t)(pack.u64PTS * 9 / 100);   // us -> 90 kHz
		if (sock >= 0) rtp_frame(data, pack.u32Len, ts);
		if (f) fwrite(data, 1, pack.u32Len, f);
		bytes += pack.u32Len;
		RK_MPI_VENC_ReleaseStream(0, &s);
		n++;
		uint64_t t = now_us();
		if (t - last_log >= 5000000) {
			fprintf(stderr, "video: %d frames, %.0f kbps (target %d), rtp %lu pkts %lu err, txpwr idx %d\n", n,
			        bytes * 8.0 / ((t - last_log) / 1000.0), cfg.kbps, tx_pkts, tx_err, txpwr_idx());
			last_log = t;
			bytes = 0;
		}
		if (cfg.frames > 0 && n >= cfg.frames) quit = true;
	}
	if (f) fclose(f);
	return NULL;
}

static void usage(const char *p) {
	fprintf(stderr,
	        "%s [-e h265|h264] [-w W] [-h H] [-f fps] [-b kbps] [-g gop] [-d ip] [-p port(0=off)]\n"
	        "   [-m rtp_mtu] [-a iq_dir] [-o file] [-c frames] [-x mirror] [-y flip] [-r rotate180]\n"
	        "   [-F fb_port -C wfb_tx_ctl_port -P mcs:k:n:kbps:snr,... [-B bw] [-G long|short] [-S stbc] [-L ldpc]]\n", p);
	exit(1);
}

int main(int argc, char **argv) {
	int c, ret = 1;
	static struct abr abr;
	while ((c = getopt(argc, argv, "e:w:h:f:b:g:d:p:m:a:o:c:xyrF:C:P:B:G:S:L:")) != -1) {
		switch (c) {
		case 'e': cfg.codec = !strcmp(optarg, "h264") ? RK_VIDEO_ID_AVC : RK_VIDEO_ID_HEVC; break;
		case 'w': cfg.w = atoi(optarg); break;
		case 'h': cfg.h = atoi(optarg); break;
		case 'f': cfg.fps = atoi(optarg); break;
		case 'b': cfg.kbps = atoi(optarg); break;
		case 'g': cfg.gop = atoi(optarg); break;
		case 'd': cfg.dst = optarg; break;
		case 'p': cfg.port = atoi(optarg); break;
		case 'm': cfg.mtu = atoi(optarg); break;
		case 'a': cfg.iq = optarg; break;
		case 'o': cfg.out = optarg; break;
		case 'c': cfg.frames = atoi(optarg); break;
		case 'x': cfg.mirror = true; break;
		case 'y': cfg.flip = true; break;
		case 'r': cfg.mirror = cfg.flip = true; break;
		case 'F': cfg.fb_port = atoi(optarg); break;
		case 'C': cfg.txctl_port = atoi(optarg); break;
		case 'P': cfg.profiles = optarg; break;
		case 'B': cfg.bw = atoi(optarg); break;
		case 'G': cfg.short_gi = !strcmp(optarg, "short"); break;
		case 'S': cfg.stbc = atoi(optarg); break;
		case 'L': cfg.ldpc = atoi(optarg) != 0; break;
		default: usage(argv[0]);
		}
	}
	if (cfg.mtu < 200 || cfg.mtu > (int)sizeof(pkt)) usage(argv[0]);
	bool use_abr = cfg.fb_port > 0;
	if (use_abr) {
		abr_init(&abr);
		if (!cfg.txctl_port || !cfg.profiles || abr_parse_profiles(&abr, cfg.profiles) < 0) {
			fprintf(stderr, "abr: need -C port and a valid -P profile list\n");
			usage(argv[0]);
		}
		cfg.kbps = abr.prof[0].kbps;
		for (int i = 0; i < abr.nprof; i++)
			fprintf(stderr, "abr: P%d mcs %d fec %d/%d %d kbps, snr >= %d\n", i, abr.prof[i].mcs,
			        abr.prof[i].k, abr.prof[i].n, abr.prof[i].kbps, abr.prof[i].snr);
	}
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	srand(now_us());
	rtp_ssrc = rand();
	rtp_seq = rand();

	if (cfg.port > 0) {
		sock = socket(AF_INET, SOCK_DGRAM, 0);
		memset(&dst, 0, sizeof(dst));
		dst.sin_family = AF_INET;
		dst.sin_port = htons(cfg.port);
		if (sock < 0 || inet_aton(cfg.dst, &dst.sin_addr) == 0) {
			fprintf(stderr, "bad destination %s\n", cfg.dst);
			return 1;
		}
	}
	fprintf(stderr, "video: %s %dx%d@%d %d kbps gop %d -> %s:%d mtu %d%s%s\n",
	        cfg.codec == RK_VIDEO_ID_AVC ? "h264" : "h265", cfg.w, cfg.h, cfg.fps, cfg.kbps,
	        cfg.gop, cfg.dst, cfg.port, cfg.mtu, cfg.out ? ", file " : "", cfg.out ? cfg.out : "");

	if (isp_start(cfg.iq)) {
		fprintf(stderr, "isp start failed\n");
		goto out;
	}
	if (RK_MPI_SYS_Init() != RK_SUCCESS) goto out_isp;
	if (vi_start()) { fprintf(stderr, "vi start failed\n"); goto out_sys; }
	if (venc_start()) { fprintf(stderr, "venc start failed\n"); goto out_vi; }

	MPP_CHN_S src = {.enModId = RK_ID_VI, .s32DevId = 0, .s32ChnId = 0};
	MPP_CHN_S dstc = {.enModId = RK_ID_VENC, .s32DevId = 0, .s32ChnId = 0};
	if (RK_MPI_SYS_Bind(&src, &dstc) != RK_SUCCESS) { fprintf(stderr, "bind failed\n"); goto out_venc; }

	pthread_t th;
	pthread_create(&th, NULL, stream_loop, NULL);
	if (use_abr) {
		struct abr_io_cfg io = {
			.fb_port = cfg.fb_port, .txctl_port = cfg.txctl_port, .bw = cfg.bw, .stbc = cfg.stbc,
			.ldpc = cfg.ldpc, .short_gi = cfg.short_gi,
			.set_bitrate = venc_set_bitrate, .request_idr = venc_request_idr, .quit = &quit,
		};
		if (abr_io_start(&abr, &io)) fprintf(stderr, "abr: not started, fixed profile P0\n");
	}
	while (!quit) usleep(100000);
	abr_io_stop();
	pthread_join(th, NULL);
	ret = 0;

	RK_MPI_SYS_UnBind(&src, &dstc);
out_venc:
	RK_MPI_VENC_StopRecvFrame(0);
	RK_MPI_VENC_DestroyChn(0);
out_vi:
	RK_MPI_VI_DisableChn(0, 0);
	RK_MPI_VI_DisableDev(0);
out_sys:
	RK_MPI_SYS_Exit();
out_isp:
	isp_stop();
out:
	if (sock >= 0) close(sock);
	fprintf(stderr, "video: exit %d\n", ret);
	return ret;
}
