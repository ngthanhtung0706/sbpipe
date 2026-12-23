// SPDX-License-Identifier: GPL-2.0
/*
 * sbtest - bộ test người dùng cho sbpipe.
 *
 * Mỗi test chạy trong một tiến trình con riêng, có hạn giờ: test bị treo bị
 * giết và tính là trượt. Trước và sau mỗi test, tiến trình cha đọc /dev/kmsg;
 * nếu kernel in BUG/WARNING/KASAN/lockdep... trong lúc test chạy thì test đó trượt.
 *
 * "Đang ngủ" được xác nhận bằng trạng thái S trong /proc, không đoán bằng usleep.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"

static unsigned int cap;		/* capacity đọc từ sysfs */
static int stress_sec = 65;
static uint64_t seed = 0x5b91e0;

/* ---------- tiện ích ---------- */

static void die(int line, const char *fmt, ...)
{
	va_list ap;

	printf("#   dong %d: ", line);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	fflush(stdout);
	_exit(1);
}
#define FAIL(...)	die(__LINE__, __VA_ARGS__)
#define CHECK(c, ...)	do { if (!(c)) FAIL(__VA_ARGS__); } while (0)
/* Lời gọi phải trả đúng giá trị mong đợi. */
#define EXPECT(call, want) do {						\
	errno = 0;							\
	long r_ = (call), w_ = (want);					\
	if (r_ != w_)							\
		FAIL("%s = %ld (errno %d), mong doi %ld",		\
		     #call, r_, errno, w_);				\
} while (0)
/* Lời gọi phải trả -1 với errno cho trước. */
#define EXPECT_ERR(call, e) do {					\
	errno = 0;							\
	long r_ = (call); int e_ = errno;				\
	if (r_ != -1 || e_ != (e))					\
		FAIL("%s = %ld (%s), mong doi -1 (%s)",			\
		     #call, r_, strerror(e_), strerror(e));		\
} while (0)

static uint64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000ull + t.tv_nsec / 1000000;
}

static uint64_t rnd(uint64_t *s)	/* xorshift64* */
{
	*s ^= *s >> 12;
	*s ^= *s << 25;
	*s ^= *s >> 27;
	return *s * 0x2545f4914f6cdd1dull;
}

static int xopen(const char *path, int flags)
{
	int fd = open(path, flags);

	CHECK(fd >= 0, "open(%s, 0x%x): %s", path, flags, strerror(errno));
	return fd;
}

static void *xmalloc(size_t n)
{
	void *p = calloc(1, n);

	CHECK(p, "het bo nho");
	return p;
}

/* Byte thứ i của luồng mẫu dùng chung cho nhiều test. */
static uint8_t pat(uint64_t i)
{
	return (i * 167 + (i >> 8) * 13 + 5) & 0xff;
}

static void put_pat(int fd, uint64_t from, size_t n)
{
	uint8_t b[256];

	while (n) {
		size_t k = n < sizeof(b) ? n : sizeof(b);

		for (size_t i = 0; i < k; i++)
			b[i] = pat(from + i);
		ssize_t r = write(fd, b, k);

		CHECK(r > 0, "ghi mau: %zd %s", r, strerror(errno));
		from += r;
		n -= r;
	}
}

static void get_pat(int fd, uint64_t from, size_t n)
{
	uint8_t b[300];

	while (n) {
		ssize_t r = read(fd, b, n < sizeof(b) ? n : sizeof(b));

		CHECK(r > 0, "doc mau: %zd %s, con thieu %zu", r, strerror(errno), n);
		for (ssize_t i = 0; i < r; i++)
			CHECK(b[i] == pat(from + i), "byte %llu = %02x, mong doi %02x",
			      (unsigned long long)(from + i), b[i], pat(from + i));
		from += r;
		n -= r;
	}
}

/* ---------- một lời gọi chạy ở luồng phụ, để quan sát nó ngủ ---------- */

struct op {
	enum { OP_READ, OP_WRITE, OP_POLL } kind;
	int fd;
	void *buf;
	size_t len;
	short events, revents;
	ssize_t ret;
	int err;
	_Atomic int tid, done;
	pthread_t th;
};

static void *op_main(void *arg)
{
	struct op *o = arg;
	struct pollfd p = { .fd = o->fd, .events = o->events };

	o->tid = syscall(SYS_gettid);
	errno = 0;
	if (o->kind == OP_READ)
		o->ret = read(o->fd, o->buf, o->len);
	else if (o->kind == OP_WRITE)
		o->ret = write(o->fd, o->buf, o->len);
	else
		o->ret = poll(&p, 1, -1);
	o->err = errno;
	o->revents = p.revents;
	o->done = 1;
	return NULL;
}

static void op_start(struct op *o)
{
	o->tid = o->done = 0;
	CHECK(!pthread_create(&o->th, NULL, op_main, o), "pthread_create");
}

static char task_state(int tid)
{
	char path[64], buf[256], *p;
	int fd, n;

	snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return '?';
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	p = strrchr(buf, ')');
	return p && p[1] ? p[2] : '?';
}

/* Đợi đến khi lời gọi thật sự ngủ: 10 mẫu liên tiếp đều ở trạng thái S. */
static void op_asleep(struct op *o, const char *what)
{
	uint64_t end = now_ms() + 5000;
	int streak = 0;

	while (streak < 10) {
		CHECK(!o->done, "%s: tra ve %zd (%s) thay vi ngu", what, o->ret,
		      strerror(o->err));
		CHECK(now_ms() < end, "%s: khong thay ngu sau 5 s", what);
		streak = o->tid && task_state(o->tid) == 'S' ? streak + 1 : 0;
		usleep(2000);
	}
}

static void op_finish(struct op *o, const char *what)
{
	uint64_t end = now_ms() + 5000;

	while (!o->done) {
		CHECK(now_ms() < end, "%s: khong duoc danh thuc sau 5 s", what);
		usleep(500);
	}
	pthread_join(o->th, NULL);
}

static short poll_now(int fd)
{
	struct pollfd p = { .fd = fd, .events = POLLIN | POLLOUT };

	CHECK(poll(&p, 1, 0) >= 0, "poll: %s", strerror(errno));
	return p.revents;
}

/* ---------- cấu trúc ---------- */

static void t_nodes(void)
{
	struct stat a, b;
	uint8_t c;

	CHECK(!stat(DEV0, &a) && !stat(DEV1, &b), "thieu node thiet bi");
	CHECK(S_ISCHR(a.st_mode) && S_ISCHR(b.st_mode), "khong phai char device");
	CHECK(major(a.st_rdev) == major(b.st_rdev) && minor(a.st_rdev) == 0 &&
	      minor(b.st_rdev) == 1, "major/minor sai");
	CHECK(!access("/sys/class/sbpipe/sbpipe0/dev", R_OK) &&
	      !access("/sys/class/sbpipe/sbpipe1/dev", R_OK), "thieu class/device");

	/* Làm đầy sbpipe0; sbpipe1 phải vẫn rỗng, ghi được, và reader của nó vẫn ngủ. */
	int f0 = xopen(DEV0, O_RDWR | O_NONBLOCK);
	int f1 = xopen(DEV1, O_RDWR);
	struct op r = { .kind = OP_READ, .fd = f1, .buf = &c, .len = 1 };

	op_start(&r);
	op_asleep(&r, "reader sbpipe1");
	put_pat(f0, 0, cap);
	EXPECT_ERR(write(f0, "x", 1), EAGAIN);
	op_asleep(&r, "reader sbpipe1 sau khi ghi sbpipe0");
	EXPECT(write(f1, "k", 1), 1);
	op_finish(&r, "reader sbpipe1");
	CHECK(r.ret == 1 && c == 'k', "sbpipe1 nhan sai du lieu");
	get_pat(f0, 0, cap);
}

static void t_espipe(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	char b[4];

	EXPECT_ERR(lseek(fd, 0, SEEK_SET), ESPIPE);
	EXPECT_ERR(lseek(fd, 0, SEEK_CUR), ESPIPE);
	EXPECT_ERR(lseek(fd, 0, SEEK_END), ESPIPE);
	EXPECT_ERR(pread(fd, b, 4, 0), ESPIPE);
	EXPECT_ERR(pwrite(fd, b, 4, 0), ESPIPE);
}

/* ---------- đọc ---------- */

/*
 * So driver với một mô hình hàng đợi trong user space qua các thao tác ngẫu
 * nhiên: giá trị trả về, nội dung và mặt nạ poll đều phải khớp tuyệt đối.
 */
static void t_model(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	uint64_t in = 0, out = 0, s = seed, steps;
	size_t max = 2 * (size_t)cap + 100;
	uint8_t *b = xmalloc(max);

	for (steps = 0; steps < 30000; steps++) {
		size_t used = in - out, room = cap - used, len;
		ssize_t want;
		uint64_t k = rnd(&s);
		bool wr = k & 1;

		len = (k & 6) ? 1 + (k >> 8) % 64 : 1 + (k >> 8) % max;
		if (wr) {
			for (size_t i = 0; i < len; i++)
				b[i] = pat(in + i);
			want = room >= (len <= 64 ? len : 1) ?
				(ssize_t)(len < room ? len : room) : -1;
		} else {
			want = used ? (ssize_t)(len < used ? len : used) : -1;
		}
		errno = 0;
		ssize_t got = wr ? write(fd, b, len) : read(fd, b, len);

		CHECK(got == want && (got >= 0 || errno == EAGAIN),
		      "buoc %llu: %s(%zu) khi used=%zu: duoc %zd, mo hinh %zd",
		      (unsigned long long)steps, wr ? "write" : "read", len, used, got, want);
		if (wr && got > 0)
			in += got;
		for (ssize_t i = 0; !wr && i < got; i++, out++)
			CHECK(b[i] == pat(out), "buoc %llu: byte %llu sai",
			      (unsigned long long)steps, (unsigned long long)out);
		short ev = (in != out ? POLLIN : 0) | (in - out < cap ? POLLOUT : 0);

		CHECK(poll_now(fd) == ev, "buoc %llu: poll khac mo hinh",
		      (unsigned long long)steps);
	}
	printf("#   %llu buoc, %llu byte, vong qua cuoi ring %llu lan\n",
	       (unsigned long long)steps, (unsigned long long)in,
	       (unsigned long long)(in / cap));
}

static void t_read_sleep(void)
{
	int r = xopen(DEV0, O_RDWR), w = xopen(DEV0, O_WRONLY);
	uint8_t b[100] = { 0 };
	struct op o = { .kind = OP_READ, .fd = r, .buf = b, .len = sizeof(b) };

	op_start(&o);
	op_asleep(&o, "read buffer rong");
	EXPECT(write(w, "hello", 5), 5);
	op_finish(&o, "read");
	CHECK(o.ret == 5 && !memcmp(b, "hello", 5), "read tra %zd", o.ret);
}

static void t_eof(void)
{
	int r = xopen(DEV0, O_RDONLY), w1, w2;
	uint8_t b[16];
	struct op o = { .kind = OP_READ, .fd = r, .buf = b, .len = sizeof(b) };

	EXPECT(read(r, b, 16), 0);		/* chưa có writer nào */

	w1 = xopen(DEV0, O_WRONLY);
	w2 = xopen(DEV0, O_WRONLY);
	op_start(&o);
	op_asleep(&o, "read khi con 2 writer");
	close(w1);
	op_asleep(&o, "read khi con 1 writer");
	close(w2);
	op_finish(&o, "read khi writer cuoi dong");
	CHECK(o.ret == 0, "mong doi EOF, duoc %zd", o.ret);

	w1 = xopen(DEV0, O_WRONLY);		/* dữ liệu còn lại phải ra trước EOF */
	EXPECT(write(w1, "cuoi", 4), 4);
	close(w1);
	EXPECT(read(r, b, 16), 4);
	EXPECT(read(r, b, 16), 0);
}

/* ---------- ghi ---------- */

static void t_write_partial(void)
{
	int fd = xopen(DEV0, O_RDWR);	/* chặn: phải trả ngay, không ngủ chờ thêm chỗ */
	size_t big = cap + 100;
	uint8_t *b = xmalloc(big);
	unsigned int rooms[] = { 1, 7, 63, cap / 2, cap };

	for (size_t i = 0; i < big; i++)
		b[i] = pat(cap + i);
	for (unsigned int i = 0; i < 5; i++) {
		unsigned int room = rooms[i], fill = cap - room;

		put_pat(fd, cap - fill, fill);
		EXPECT(write(fd, b, big), room);
		get_pat(fd, cap - fill, cap);
	}
}

static void t_write_sleep(void)
{
	int w = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY);
	uint8_t b[100], c[3];
	struct op o = { .kind = OP_WRITE, .fd = w, .buf = b, .len = sizeof(b) };

	for (int i = 0; i < 100; i++)
		b[i] = pat(cap + i);
	put_pat(w, 0, cap);
	op_start(&o);
	op_asleep(&o, "write buffer day");
	EXPECT(read(r, c, 3), 3);
	op_finish(&o, "write");
	CHECK(o.ret == 3, "write tra %zd, mong doi 3 (cho vua giai phong)", o.ret);
	get_pat(r, 3, cap);
}

/* Với mọi len 1..64 và mọi chỗ trống < len: không lưu một phần; đủ chỗ thì lưu trọn. */
static void t_atomic_fit(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK), w = xopen(DEV0, O_WRONLY);
	uint8_t b[64];
	uint64_t in = 0, out = 0;

	for (unsigned int len = 1; len <= 64; len++)
		for (unsigned int room = 0; room <= len; room++) {
			size_t fill = cap - room;

			put_pat(fd, in, fill);
			in += fill;
			for (unsigned int i = 0; i < len; i++)
				b[i] = pat(in + i);
			if (room < len) {
				EXPECT_ERR(write(fd, b, len), EAGAIN);
			} else {
				EXPECT(write(fd, b, len), len);
				in += len;
			}
			get_pat(fd, out, in - out);
			out = in;
			EXPECT_ERR(read(fd, b, 1), EAGAIN);
		}

	/* Ghi chặn 64 byte: có 63 byte trống vẫn phải ngủ, thêm 1 byte thì xong. */
	struct op o = { .kind = OP_WRITE, .fd = w, .buf = b, .len = 64 };

	put_pat(fd, in, cap);
	for (int i = 0; i < 64; i++)
		b[i] = pat(in + cap + i);
	op_start(&o);
	op_asleep(&o, "write 64 khi day");
	if (cap > 64) {
		get_pat(fd, in, 63);
		op_asleep(&o, "write 64 khi trong 63");
		get_pat(fd, in + 63, 1);
	} else {
		get_pat(fd, in, 64);
	}
	op_finish(&o, "write 64");
	CHECK(o.ret == 64, "write tra %zd", o.ret);
	get_pat(fd, in + 64, cap);
}

/* Bốn writer ghi gói dài ngẫu nhiên 8..64; một reader tách gói từ luồng byte. */
#define MIX_N 3000
static void *mix_writer(void *arg)
{
	int id = (intptr_t)arg, fd = xopen(DEV0, O_WRONLY);
	uint64_t s = seed + 77 * (id + 1);
	uint8_t b[64];

	for (uint32_t seq = 0; seq < MIX_N; seq++) {
		int len = 8 + rnd(&s) % 57;

		b[0] = 0xA5;
		b[1] = id;
		b[2] = len;
		b[3] = 0x5A;
		memcpy(b + 4, &seq, 4);
		for (int i = 8; i < len; i++)
			b[i] = pat(seq * 31ull + id * 7 + i);
		EXPECT(write(fd, b, len), len);
	}
	close(fd);
	return NULL;
}

/* Đọc đúng n byte của luồng, lấy từ driver theo khối cỡ ngẫu nhiên 1..500. */
static void read_full(int fd, uint8_t *b, size_t n)
{
	static uint8_t stash[500];
	static size_t at, have;
	static uint64_t s = 99;

	while (n--) {
		if (at == have) {
			ssize_t r = read(fd, stash, 1 + rnd(&s) % sizeof(stash));

			CHECK(r > 0, "luong ket thuc giua goi (%zd)", r);
			at = 0;
			have = r;
		}
		*b++ = stash[at++];
	}
}

static void t_atomic_mix(void)
{
	int keep = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY);
	pthread_t th[4];
	uint32_t next[4] = { 0 }, seq;
	uint8_t b[64];

	for (intptr_t i = 0; i < 4; i++)
		pthread_create(&th[i], NULL, mix_writer, (void *)i);
	for (int n = 0; n < 4 * MIX_N; n++) {
		read_full(r, b, 8);
		CHECK(b[0] == 0xA5 && b[3] == 0x5A && b[1] < 4 && b[2] >= 8 && b[2] <= 64,
		      "goi %d: header hong %02x %02x %02x %02x", n, b[0], b[1], b[2], b[3]);
		read_full(r, b + 8, b[2] - 8);
		memcpy(&seq, b + 4, 4);
		CHECK(seq == next[b[1]], "writer %d: nhan goi %u, mong doi %u",
		      b[1], seq, next[b[1]]);
		next[b[1]]++;
		for (int i = 8; i < b[2]; i++)
			CHECK(b[i] == pat(seq * 31ull + b[1] * 7 + i),
			      "writer %d goi %u: byte %d bi tron", b[1], seq, i);
	}
	for (int i = 0; i < 4; i++)
		pthread_join(th[i], NULL);
	close(keep);
	EXPECT(read(r, b, 1), 0);
}

/* ---------- không chặn, tín hiệu, con trỏ xấu ---------- */

static void t_nonblock(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	uint8_t b[100] = { 0 };

	EXPECT_ERR(read(fd, b, 10), EAGAIN);
	put_pat(fd, 0, cap);
	EXPECT_ERR(write(fd, b, 1), EAGAIN);
	EXPECT_ERR(write(fd, b, 100), EAGAIN);
	get_pat(fd, 0, cap);
	EXPECT_ERR(read(fd, b, 10), EAGAIN);
	EXPECT(read(fd, b, 0), 0);
	EXPECT(write(fd, b, 0), 0);
}

static _Atomic int sig_hits;
static void on_sig(int s)
{
	(void)s;
	sig_hits++;
}

static void arm_signal(int flags)
{
	struct sigaction sa = { .sa_handler = on_sig, .sa_flags = flags };

	sigaction(SIGUSR1, &sa, NULL);
}

static void kick(struct op *o)
{
	int before = sig_hits;
	uint64_t end = now_ms() + 3000;

	syscall(SYS_tgkill, getpid(), o->tid, SIGUSR1);
	while (sig_hits == before) {
		CHECK(now_ms() < end, "tin hieu khong danh thuc duoc loi goi");
		usleep(500);
	}
}

/*
 * -ERESTARTSYS không lộ ra user, nhưng phân biệt được với -EINTR:
 * không SA_RESTART -> EINTR;  có SA_RESTART -> kernel tự gọi lại, vẫn ngủ tiếp.
 */
static void t_signal(void)
{
	int fd = xopen(DEV0, O_RDWR);
	uint8_t b[64], c[64];

	for (int wr = 0; wr < 2; wr++) {
		struct op o = { .kind = wr ? OP_WRITE : OP_READ, .fd = fd, .buf = b, .len = 64 };

		for (int i = 0; i < 64; i++)
			b[i] = pat(cap + i);
		if (wr)
			put_pat(fd, 0, cap);

		arm_signal(0);
		op_start(&o);
		op_asleep(&o, "truoc tin hieu");
		kick(&o);
		op_finish(&o, "EINTR");
		CHECK(o.ret == -1 && o.err == EINTR, "%s: ret %zd %s, mong doi EINTR",
		      wr ? "write" : "read", o.ret, strerror(o.err));

		arm_signal(SA_RESTART);
		op_start(&o);
		op_asleep(&o, "truoc tin hieu SA_RESTART");
		kick(&o);
		op_asleep(&o, "sau tin hieu SA_RESTART");
		if (wr) {
			get_pat(fd, 0, 64);
			op_finish(&o, "write chay lai");
			CHECK(o.ret == 64, "write chay lai tra %zd", o.ret);
			get_pat(fd, 64, cap);	/* lần bị ngắt không để lại byte nào */
		} else {
			memset(c, 'r', 64);
			EXPECT(write(fd, c, 64), 64);
			op_finish(&o, "read chay lai");
			CHECK(o.ret == 64 && !memcmp(b, c, 64), "read chay lai sai");
		}
	}
}

static void t_efault(void)
{
	int fd = xopen(DEV0, O_RDWR | O_NONBLOCK);
	long pg = sysconf(_SC_PAGESIZE);
	uint8_t *m = mmap(NULL, 2 * pg, PROT_READ | PROT_WRITE,
			  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	uint64_t base = 0;

	CHECK(m != MAP_FAILED && !mprotect(m + pg, pg, PROT_NONE), "mmap");
	void *bad[] = {
		NULL,				/* không ánh xạ */
		(void *)0xffff800000000000ull,	/* địa chỉ kernel */
		m + pg,				/* trang cấm truy cập */
		m + pg - 20,			/* 20 byte đầu tốt, phần sau hỏng */
	};

	/* Lặp ở nhiều vị trí để cả đoạn nối cuối/đầu ring cũng bị lỗi giữa chừng. */
	for (unsigned int shift = 0; shift < 2 * cap; shift += cap / 16 + 1) {
		unsigned int have = cap / 2;	/* một nửa dữ liệu, một nửa trống */

		put_pat(fd, base, have);
		for (int i = 0; i < 4; i++) {
			EXPECT_ERR(read(fd, bad[i], 32), EFAULT);
			EXPECT_ERR(write(fd, bad[i], 32), EFAULT);
		}
		/* Số byte không đổi: còn đúng cap - have chỗ; nội dung còn nguyên. */
		put_pat(fd, base + have, cap - have);
		EXPECT_ERR(write(fd, m, 1), EAGAIN);
		get_pat(fd, base, cap);
		EXPECT_ERR(read(fd, m, 1), EAGAIN);
		base += cap;
		put_pat(fd, base, cap / 16 + 1);	/* dịch điểm bắt đầu trong ring */
		get_pat(fd, base, cap / 16 + 1);
		base += cap / 16 + 1;
	}
}

/* ---------- poll ---------- */

static void t_poll_level(void)
{
	int r = xopen(DEV0, O_RDONLY), w;

	CHECK(poll_now(r) == POLLHUP, "rong, khong writer: phai la HUP");
	w = xopen(DEV0, O_WRONLY);
	CHECK(poll_now(r) == 0, "rong, co writer: reader khong san sang");
	CHECK(poll_now(w) == POLLOUT, "rong: writer phai ghi duoc");
	put_pat(w, 0, 1);
	CHECK(poll_now(r) == POLLIN && poll_now(w) == POLLOUT, "1 byte: IN va OUT");
	put_pat(w, 1, cap - 1);
	CHECK(poll_now(r) == POLLIN && poll_now(w) == 0, "day: chi IN");
	get_pat(r, 0, 1);
	CHECK(poll_now(w) == POLLOUT, "trong 1 byte: phai bao ghi duoc");
	close(w);
	CHECK(poll_now(r) == (POLLIN | POLLHUP), "con du lieu, het writer: IN|HUP");
	get_pat(r, 1, cap - 1);
	CHECK(poll_now(r) == POLLHUP, "het du lieu, het writer: HUP");
}

static void t_poll_wake(void)
{
	int r = xopen(DEV0, O_RDONLY), w = xopen(DEV0, O_WRONLY);
	struct op o = { .kind = OP_POLL, .fd = r, .events = POLLIN };

	op_start(&o);
	op_asleep(&o, "poll IN");
	put_pat(w, 0, 1);
	op_finish(&o, "poll IN");
	CHECK(o.ret == 1 && o.revents == POLLIN, "revents=%x", o.revents);

	put_pat(w, 1, cap - 1);
	o = (struct op){ .kind = OP_POLL, .fd = w, .events = POLLOUT };
	op_start(&o);
	op_asleep(&o, "poll OUT");
	get_pat(r, 0, cap);
	op_finish(&o, "poll OUT");
	CHECK(o.ret == 1 && o.revents == POLLOUT, "revents=%x", o.revents);

	o = (struct op){ .kind = OP_POLL, .fd = r, .events = POLLIN };
	op_start(&o);
	op_asleep(&o, "poll HUP");
	close(w);
	op_finish(&o, "poll HUP");
	CHECK(o.ret == 1 && o.revents == POLLHUP, "revents=%x", o.revents);
}

/* ---------- đồng thời ---------- */

/* Khi một bên đang ngủ, lock phải rảnh: mọi thao tác khác vẫn chạy xong ngay. */
static void t_lock_free_sleep(void)
{
	int fd = xopen(DEV0, O_RDWR), nb = xopen(DEV0, O_RDWR | O_NONBLOCK);
	uint8_t b[64] = { 0 }, c;
	struct op o = { .kind = OP_READ, .fd = fd, .buf = &c, .len = 1 };

	op_start(&o);
	op_asleep(&o, "read");
	EXPECT_ERR(read(nb, b, 1), EAGAIN);
	CHECK(poll_now(nb) == POLLOUT, "poll khi reader ngu");
	close(xopen(DEV0, O_WRONLY));
	EXPECT(write(nb, "x", 1), 1);
	op_finish(&o, "read");

	put_pat(nb, 0, cap);
	o = (struct op){ .kind = OP_WRITE, .fd = fd, .buf = b, .len = 64 };
	op_start(&o);
	op_asleep(&o, "write");
	EXPECT_ERR(write(nb, b, 1), EAGAIN);
	CHECK(poll_now(nb) == POLLIN, "poll khi writer ngu");
	close(xopen(DEV0, O_WRONLY));
	get_pat(nb, 0, 64);
	op_finish(&o, "write");
}

/* N lời gọi cùng ngủ, chỉ đủ tài nguyên cho một: đúng một thành công, còn lại ngủ tiếp. */
#define HERD 8
static void herd(int wr)
{
	int fd = xopen(DEV0, O_RDWR), nb = xopen(DEV0, O_RDWR | O_NONBLOCK);
	struct op o[HERD];
	uint8_t b[HERD][64], tmp[64];
	int alive = HERD;

	memset(b, 0, sizeof(b));
	if (wr)
		put_pat(nb, 0, cap);
	for (int i = 0; i < HERD; i++) {
		o[i] = (struct op){ .kind = wr ? OP_WRITE : OP_READ, .fd = fd,
				    .buf = b[i], .len = 64 };
		op_start(&o[i]);
	}
	for (int i = 0; i < HERD; i++)
		op_asleep(&o[i], "bay dan");

	for (; alive; alive--) {
		if (wr)
			EXPECT(read(nb, tmp, 64), 64);
		else
			EXPECT(write(nb, "z", 1), 1);
		uint64_t end = now_ms() + 5000;
		int done = 0;

		while (!done && now_ms() < end)
			for (int i = 0; i < HERD; i++)
				done += o[i].done == 1;
		usleep(20000);			/* cho kẻ dậy sai kịp trả về */
		done = 0;
		for (int i = 0; i < HERD; i++) {
			if (o[i].done != 1)
				continue;
			done++;
			o[i].done = 2;		/* đã tính */
			CHECK(o[i].ret == (wr ? 64 : 1), "%s tra %zd du khong co %s",
			      wr ? "write" : "read", o[i].ret, wr ? "cho" : "du lieu");
		}
		CHECK(done == 1, "%d loi goi hoan tat, mong doi dung 1", done);
	}
	for (int i = 0; i < HERD; i++)
		pthread_join(o[i].th, NULL);
	while (read(nb, tmp, 64) > 0)
		;
	close(fd);
	close(nb);
}

static void t_herd(void)
{
	for (int round = 0; round < 5; round++) {
		herd(0);
		herd(1);
	}
}

/*
 * Stress. sbpipe0: NW writer và NR reader trao đổi gói 64 byte; mỗi gói có
 * (writer, seq, nội dung sinh từ writer+seq). Reader kiểm từng byte và đánh dấu
 * seq vào bitmap chung: bit đã bật -> đọc hai lần, bit còn thiếu cuối cùng -> mất.
 * sbpipe1: cùng lúc, một cặp reader/writer truyền luồng cỡ ngẫu nhiên, so từng byte.
 * Luồng số lẻ dùng O_NONBLOCK + poll để cả hai đường chờ cùng bị ép tải.
 */
#define NW 4
#define NR 4
#define SEQ_MAX (1u << 26)
struct pkt {
	uint32_t magic, wid;
	uint64_t seq;
	uint64_t body[6];
};
_Static_assert(sizeof(struct pkt) == 64, "goi phai dung 64 byte");

static _Atomic uint64_t *seen[NW];
static uint64_t sent[NW], got_by[NR];
static _Atomic int stop;
static _Atomic uint64_t eagains, eintrs, stream_bytes;

static void fill_pkt(struct pkt *p, uint32_t wid, uint64_t seq)
{
	uint64_t s = (seq + 1) * 0x9e3779b97f4a7c15ull ^ (wid + 1);

	p->magic = 0x53425031;
	p->wid = wid;
	p->seq = seq;
	for (int i = 0; i < 6; i++)
		p->body[i] = rnd(&s);
}

/* Trả về số byte; tự xử lý EAGAIN (bằng poll) và EINTR. */
static ssize_t io_retry(int wr, int fd, void *b, size_t n)
{
	for (;;) {
		ssize_t r = wr ? write(fd, b, n) : read(fd, b, n);

		if (r >= 0)
			return r;
		if (errno == EINTR) {
			eintrs++;
		} else if (errno == EAGAIN) {
			struct pollfd p = { .fd = fd, .events = wr ? POLLOUT : POLLIN };

			eagains++;
			poll(&p, 1, 1000);
		} else {
			FAIL("stress %s: %s", wr ? "write" : "read", strerror(errno));
		}
	}
}

struct arg { int id, fd; };

static void *st_writer(void *v)
{
	struct arg *a = v;
	struct pkt p;

	for (; !stop && sent[a->id] < SEQ_MAX; sent[a->id]++) {
		fill_pkt(&p, a->id, sent[a->id]);
		ssize_t r = io_retry(1, a->fd, &p, 64);

		CHECK(r == 64, "write 64 tra %zd", r);
	}
	close(a->fd);
	return NULL;
}

static void *st_reader(void *v)
{
	struct arg *a = v;
	uint64_t last[NW] = { 0 };	/* seq + 1 của gói gần nhất */
	struct pkt p, w;
	ssize_t r;

	while ((r = io_retry(0, a->fd, &p, 64)) > 0) {
		CHECK(r == 64, "read tra %zd, goi bi xe", r);
		CHECK(p.magic == 0x53425031 && p.wid < NW && p.seq < SEQ_MAX,
		      "reader %d: header hong magic=%08x wid=%u seq=%llu", a->id,
		      p.magic, p.wid, (unsigned long long)p.seq);
		fill_pkt(&w, p.wid, p.seq);
		CHECK(!memcmp(&p, &w, 64), "reader %d: goi w%u/%llu bi tron", a->id,
		      p.wid, (unsigned long long)p.seq);
		CHECK(p.seq + 1 > last[p.wid], "reader %d: w%u seq %llu den sau %llu", a->id,
		      p.wid, (unsigned long long)p.seq, (unsigned long long)last[p.wid] - 1);
		last[p.wid] = p.seq + 1;
		uint64_t bit = 1ull << (p.seq % 64);

		CHECK(!(atomic_fetch_or(&seen[p.wid][p.seq / 64], bit) & bit),
		      "w%u/%llu bi doc hai lan", p.wid, (unsigned long long)p.seq);
		got_by[a->id]++;
	}
	/* Writer chỉ đóng file sau khi stop = 1, nên EOF trước đó là sai. */
	CHECK(stop, "reader %d: read tra 0 khi van con writer", a->id);
	return NULL;
}

static void *st_stream_w(void *v)
{
	struct arg *a = v;
	uint64_t s = seed + 1, pos = 0;
	size_t max = 3 * (size_t)cap, n;
	uint8_t *b = xmalloc(max);

	while (!stop) {
		n = 1 + rnd(&s) % max;
		for (size_t i = 0; i < n; i++)
			b[i] = pat(pos + i);
		pos += io_retry(1, a->fd, b, n);
	}
	close(a->fd);
	stream_bytes = pos;
	return NULL;
}

static void *st_stream_r(void *v)
{
	struct arg *a = v;
	uint64_t s = seed + 2, pos = 0;
	size_t max = 2 * (size_t)cap;
	uint8_t *b = xmalloc(max);
	ssize_t r;

	while ((r = io_retry(0, a->fd, b, 1 + rnd(&s) % max)) > 0)
		for (ssize_t i = 0; i < r; i++, pos++)
			CHECK(b[i] == pat(pos), "sbpipe1: byte %llu sai",
			      (unsigned long long)pos);
	CHECK(stop, "sbpipe1: read tra 0 khi van con writer");
	return (void *)(uintptr_t)pos;
}

static void stress(int sec, bool storm)
{
	enum { N = NW + NR + 2 };
	pthread_t th[N];
	struct arg a[N];
	uint64_t t0, next, total = 0, read_total = 0, s = seed;
	void *rpos;

	arm_signal(0);
	for (int i = 0; i < NW; i++)
		seen[i] = xmalloc(SEQ_MAX / 8);
	/* Mở hết file ghi trước khi reader chạy, để không có EOF giả lúc khởi động. */
	for (int i = 0; i < NW + NR; i++)
		a[i] = (struct arg){ i < NW ? i : i - NW,
			xopen(DEV0, (i < NW ? O_WRONLY : O_RDONLY) | (i & 1 ? O_NONBLOCK : 0)) };
	a[N - 2] = (struct arg){ 0, xopen(DEV1, O_WRONLY) };
	a[N - 1] = (struct arg){ 0, xopen(DEV1, O_RDONLY) };
	for (int i = 0; i < N; i++)
		CHECK(!pthread_create(&th[i], NULL, i < NW ? st_writer : i < NW + NR ?
				      st_reader : i == N - 2 ? st_stream_w : st_stream_r,
				      &a[i]), "pthread_create");

	t0 = now_ms();
	next = t0 + 15000;
	while (now_ms() < t0 + sec * 1000ull) {
		if (storm) {
			pthread_kill(th[rnd(&s) % N], SIGUSR1);
			usleep(300);
		} else {
			usleep(100000);
		}
		if (now_ms() >= next) {
			printf("#   %d/%d s\n", (int)((now_ms() - t0) / 1000), sec);
			next += 15000;
		}
	}
	stop = 1;
	t0 = now_ms() - t0;
	for (int i = 0; i < N - 1; i++)
		pthread_join(th[i], NULL);
	pthread_join(th[N - 1], &rpos);

	for (int w = 0; w < NW; w++) {
		uint64_t cnt = 0;

		CHECK(sent[w] < SEQ_MAX, "tran bitmap");
		for (uint64_t i = 0; i <= sent[w] / 64; i++)
			cnt += __builtin_popcountll(seen[w][i]);
		CHECK(cnt == sent[w], "writer %d: ghi %llu goi, doc %llu", w,
		      (unsigned long long)sent[w], (unsigned long long)cnt);
		total += sent[w];
	}
	for (int r = 0; r < NR; r++)
		read_total += got_by[r];
	CHECK(total == read_total && total, "tong goi lech");
	CHECK((uintptr_t)rpos == stream_bytes && stream_bytes, "sbpipe1: ghi %llu doc %llu",
	      (unsigned long long)stream_bytes, (unsigned long long)(uintptr_t)rpos);
	CHECK(!storm || eintrs, "khong co loi goi nao bi tin hieu ngat");
	printf("#   %llu ms; sbpipe0: %llu goi ghi = %llu goi doc (%llu byte), mat 0, trung 0\n",
	       (unsigned long long)t0, (unsigned long long)total,
	       (unsigned long long)read_total, (unsigned long long)total * 64);
	printf("#   moi writer:");
	for (int w = 0; w < NW; w++)
		printf(" %llu", (unsigned long long)sent[w]);
	printf("; moi reader:");
	for (int r = 0; r < NR; r++)
		printf(" %llu", (unsigned long long)got_by[r]);
	printf("\n#   sbpipe1: %llu byte khop tung byte; EAGAIN %llu, EINTR %llu\n",
	       (unsigned long long)stream_bytes, (unsigned long long)eagains,
	       (unsigned long long)eintrs);
}

static void t_stress(void)	{ stress(stress_sec, false); }
static void t_storm(void)	{ stress(stress_sec < 10 ? stress_sec : 10, true); }

/* ---------- khung chạy ---------- */

static const struct test {
	const char *id, *req, *name;
	void (*fn)(void);
	int sec;		/* hạn giờ; 0 = theo thời lượng stress */
} tests[] = {
	{ "S1", "CT1-3",	"hai node doc lap, class/device, dung luong",	t_nodes, 20 },
	{ "S2", "CT4",		"lseek/pread/pwrite tra ESPIPE",		t_espipe, 10 },
	{ "R1", "HV1,4,6,7,10",	"30000 thao tac ngau nhien khop mo hinh FIFO",	t_model, 120 },
	{ "R2", "HV2",		"read ngu khi rong, day khi co du lieu",	t_read_sleep, 20 },
	{ "R3", "HV3",		"EOF dung luc, sau khi het du lieu",		t_eof, 20 },
	{ "W1", "HV4",		"write lon luu toi da va tra so byte",		t_write_partial, 20 },
	{ "W2", "HV5",		"write ngu khi day, day khi co cho",		t_write_sleep, 20 },
	{ "W3", "HV6",		"write <= 64 byte: tron ven hoac khong",	t_atomic_fit, 180 },
	{ "W4", "HV6",		"4 writer goi 8..64 byte khong xen ke",		t_atomic_mix, 180 },
	{ "N1", "HV7",		"O_NONBLOCK tra EAGAIN",			t_nonblock, 10 },
	{ "N2", "HV8",		"tin hieu: EINTR, va chay lai voi SA_RESTART",	t_signal, 30 },
	{ "N3", "HV9",		"con tro xau: EFAULT, buffer nguyen ven",	t_efault, 60 },
	{ "P1", "HV10",		"poll bao dung o moi trang thai",		t_poll_level, 10 },
	{ "P2", "HV10",		"poll dang ngu duoc danh thuc IN/OUT/HUP",	t_poll_wake, 30 },
	{ "C1", "DD2",		"dang ngu thi khong giu lock",			t_lock_free_sleep, 20 },
	{ "C2", "DD1",		"8 loi goi cung ngu, chi mot duoc phuc vu",	t_herd, 60 },
	{ "C3", "DD1,HV6",	"stress 4 writer + 4 reader",			t_stress, 0 },
	{ "C4", "DD1,HV8",	"stress kem bao tin hieu",			t_storm, 0 },
};

static int kmsg = -1;
static bool skip_kmsg;
static int max_limit = 1000;

/* Đọc hết dòng kernel mới; trả về số dòng xấu (và in chúng ra). */
static int kmsg_bad(bool quiet)
{
	static const char * const bad[] = {
		"BUG:", "WARNING:", "Oops", "Unable to handle", "INFO: task",
		"INFO: rcu", "possible circular locking", "inconsistent lock",
		"kernel BUG", "Call trace:",
	};
	char b[8192];
	int n = 0;
	ssize_t r;

	while ((r = read(kmsg, b, sizeof(b) - 1)) > 0 || (r < 0 && errno == EPIPE)) {
		if (r < 0)
			continue;
		b[r] = 0;
		char *m = strchr(b, ';'), *nl;

		m = m ? m + 1 : b;
		nl = strchr(m, '\n');
		if (nl)
			*nl = 0;
		for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
			if (strstr(m, bad[i])) {
				if (n++ < 4 && !quiet)
					printf("#   dmesg: %s\n", m);
				break;
			}
	}
	return n;
}

static void drain(const char *dev)
{
	int fd = open(dev, O_RDONLY | O_NONBLOCK);
	static char b[65536];

	for (int i = 0; fd >= 0 && i < 2000 && read(fd, b, sizeof(b)) > 0; i++)
		;
	if (fd >= 0)
		close(fd);
}

static int run_one(const struct test *t, int num)
{
	uint64_t t0 = now_ms(), limit;
	int st = 0, ok;
	pid_t pid, r;

	fflush(stdout);
	kmsg_bad(true);			/* bỏ qua dòng có từ trước */
	int sec = t->sec ? t->sec : stress_sec + 30;

	limit = t0 + 1000ull * (sec < max_limit ? sec : max_limit);
	pid = fork();
	if (!pid) {
		setpgid(0, 0);
		drain(DEV0);
		drain(DEV1);
		t->fn();
		fflush(stdout);
		_exit(0);
	}
	while (!(r = waitpid(pid, &st, WNOHANG)) && now_ms() < limit)
		usleep(5000);
	ok = r == pid && WIFEXITED(st) && !WEXITSTATUS(st);
	if (!r) {
		printf("#   TREO: qua %llu s, giet test\n",
		       (unsigned long long)(limit - t0) / 1000);
		kill(pid, SIGKILL);
		for (int i = 0; i < 600 && !waitpid(pid, &st, WNOHANG); i++)
			usleep(5000);
	} else if (WIFSIGNALED(st)) {
		printf("#   test chet vi tin hieu %d\n", WTERMSIG(st));
	}
	if (!skip_kmsg && kmsg_bad(false))
		ok = 0;
	printf("%s %d - %s [%s] %s (%llu ms)\n", ok ? "ok" : "not ok", num, t->id, t->req,
	       t->name, (unsigned long long)(now_ms() - t0));
	fflush(stdout);
	return ok;
}

static bool selected(const char *list, const char *id)
{
	const char *p = list;
	size_t n = strlen(id);

	for (; list && (p = strstr(p, id)); p += n)
		if ((p == list || p[-1] == ',') && (!p[n] || p[n] == ','))
			return true;
	return !list;
}

int main(int argc, char **argv)
{
	const char *only = NULL;
	int opt, num = 0, failed = 0;
	bool quick = false;
	FILE *f;

	while ((opt = getopt(argc, argv, "t:s:r:l:qk")) != -1) {
		if (opt == 't')
			only = optarg;
		else if (opt == 's')
			stress_sec = atoi(optarg);
		else if (opt == 'r')
			seed = strtoull(optarg, NULL, 0) | 1;
		else if (opt == 'l')
			max_limit = atoi(optarg);	/* trần hạn giờ mỗi test */
		else if (opt == 'q')
			quick = true;	/* bỏ C3, C4 */
		else if (opt == 'k')
			skip_kmsg = true;	/* chỉ dùng trên kernel KCSAN */
		else
			return 2;
	}
	f = fopen("/sys/module/sbpipe/parameters/capacity", "r");
	if (!f || fscanf(f, "%u", &cap) != 1) {
		printf("Bail out! module sbpipe chua nap\n");
		return 2;
	}
	fclose(f);
	kmsg = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	if (kmsg < 0) {
		printf("Bail out! khong mo duoc /dev/kmsg (can quyen root)\n");
		return 2;
	}
	lseek(kmsg, 0, SEEK_END);
	printf("# capacity=%u seed=0x%llx\n", cap, (unsigned long long)seed);
	for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		if (!selected(only, tests[i].id) || (quick && !tests[i].sec))
			continue;
		failed += !run_one(&tests[i], ++num);
	}
	printf("# dat %d/%d\n", num - failed, num);
	return failed || !num;
}
