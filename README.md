# sbpipe

Bài tập lớn môn Lập trình điều khiển thiết bị. Driver tạo hai thiết bị `/dev/sbpipe0` và `/dev/sbpipe1` hoạt động như pipe, cho phép nhiều tiến trình đọc và ghi cùng lúc.

## Thư mục

| Đường dẫn | Nội dung |
|---|---|
| `driver/` | Mã nguồn driver, phát triển từ `simplebuf.c` |
| `simplebuf/` | `simplebuf.c` ở bài 3 của Lab 5 |
| `tests/sbtest.c` | Chương trình test (C, pthreads) |
| `tests/mutants/` | 12 bản vá làm sai driver, dùng để kiểm tra bộ test |
| `run_tests.sh` | Chạy toàn bộ test, mã thoát 0 nếu tất cả đều đạt |
| `qemu/`, `qemu.mk` | Build kernel và chạy trong QEMU |
| `docs/TEST_CASES.md` | Danh sách test case |
| `logs/` | Log chạy test |

## Chạy trên QEMU ARM64

Cần máy Ubuntu hoặc WSL2 (x86-64), còn trống khoảng 5 GB.

```sh
sudo apt install qemu-system-arm gcc-aarch64-linux-gnu flex bison bc libssl-dev libelf-dev cpio make wget patch
qemu/setup.sh                # chạy một lần để tải và build kernel
make -f qemu.mk build        # biên dịch driver và chương trình test
make -f qemu.mk test         # chạy toàn bộ test, log ghi vào logs/final.log
make -f qemu.mk kcsan        # tìm data race bằng KCSAN
make -f qemu.mk mutants      # chạy test trên 12 bản driver làm sai
make -f qemu.mk shell        # vào shell của máy ảo, thoát bằng poweroff -f
```

Dùng thử trong shell của máy ảo:

```sh
insmod driver/sbpipe.ko capacity=4096
exec 3>/dev/sbpipe0          # mở để ghi
cat /dev/sbpipe0 3>&- &      # cat chờ dữ liệu
echo xin chao >&3
exec 3>&-                    # đóng file ghi, cat kết thúc
rmmod sbpipe
```

## Chạy trên máy ảo Ubuntu

Máy ảo cần ít nhất 2 CPU.

```sh
sudo apt install build-essential linux-headers-$(uname -r)
sudo ./run_tests.sh
```

Có thể đổi thời gian stress và các giá trị `capacity` bằng biến môi trường, ví dụ `sudo STRESS=120 CAPS="64 4096" ./run_tests.sh`.
