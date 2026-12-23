# Danh sách test case

## S1

- Yêu cầu: CT1, CT2, CT3
- Điều kiện ban đầu: Vừa nạp module
- Các bước: Kiểm tra file thiết bị, major, minor. Cho một luồng đọc chờ ở sbpipe1, ghi đầy sbpipe0, sau đó ghi 1 byte vào sbpipe1
- Kết quả mong đợi: Luồng đọc sbpipe1 chỉ thức khi sbpipe1 có dữ liệu
- Tiêu chí đạt: Đủ hai thiết bị, sbpipe0 chứa đúng capacity byte và không ảnh hưởng sbpipe1

## S2

- Yêu cầu: CT4
- Điều kiện ban đầu: Buffer rỗng
- Các bước: Gọi lseek với SEEK_SET, SEEK_CUR, SEEK_END, gọi pread và pwrite
- Kết quả mong đợi: Cả 5 lần đều lỗi
- Tiêu chí đạt: errno là ESPIPE

## S3

- Yêu cầu: CT3
- Điều kiện ban đầu: Nạp không có tham số
- Các bước: Đọc giá trị capacity trong /sys/module
- Kết quả mong đợi: capacity là 4096
- Tiêu chí đạt: Đọc ra đúng 4096

## S4

- Yêu cầu: CT3
- Điều kiện ban đầu: Chưa nạp module
- Các bước: insmod với capacity lần lượt là 0, 63, 16777217, -1, abc
- Kết quả mong đợi: Không nạp được
- Tiêu chí đạt: insmod lỗi cả 5 lần, không còn file thiết bị

## R1

- Yêu cầu: HV1, HV4, HV6, HV7, HV10
- Điều kiện ban đầu: Buffer rỗng, mở O_NONBLOCK
- Các bước: Đọc, ghi ngẫu nhiên 30000 lần, mỗi lần so với một hàng đợi mô phỏng trong chương trình test
- Kết quả mong đợi: Kết quả giống hàng đợi mô phỏng
- Tiêu chí đạt: Giá trị trả về, dữ liệu và poll khớp ở mọi lần

## R2

- Yêu cầu: HV2
- Điều kiện ban đầu: Buffer rỗng, còn tiến trình ghi
- Các bước: Gọi read 100 byte, đợi luồng ngủ rồi ghi 5 byte
- Kết quả mong đợi: read ngủ, sau đó nhận 5 byte
- Tiêu chí đạt: Luồng có trạng thái S, read trả 5 và đúng dữ liệu

## R3

- Yêu cầu: HV3
- Điều kiện ban đầu: Buffer rỗng
- Các bước: Gọi read khi chưa ai mở ghi. Mở 2 file ghi, cho read ngủ rồi đóng từng file. Ghi 4 byte, đóng file rồi đọc
- Kết quả mong đợi: Còn 1 file ghi thì read vẫn ngủ, đóng hết thì trả 0
- Tiêu chí đạt: read trả 0 đúng lúc, dữ liệu còn lại được đọc hết trước khi trả 0

## W1

- Yêu cầu: HV4
- Điều kiện ban đầu: Còn trống 1, 7, 63, capacity/2 hoặc capacity byte
- Các bước: Ghi capacity + 100 byte
- Kết quả mong đợi: Ghi vừa hết chỗ trống
- Tiêu chí đạt: write trả đúng số byte trống, đọc lại đúng dữ liệu

## W2

- Yêu cầu: HV5
- Điều kiện ban đầu: Buffer đầy
- Các bước: Gọi write 100 byte, đợi luồng ngủ rồi đọc 3 byte
- Kết quả mong đợi: write ngủ, sau đó ghi được 3 byte
- Tiêu chí đạt: Luồng có trạng thái S, write trả 3

## W3

- Yêu cầu: HV6
- Điều kiện ban đầu: Chỗ trống từ 0 đến len byte
- Các bước: Ghi gói dài len, với len từ 1 đến 64. Sau đó ghi 64 byte khi chỉ trống 63 byte
- Kết quả mong đợi: Thiếu chỗ thì không ghi byte nào, đủ chỗ thì ghi cả gói
- Tiêu chí đạt: Đúng với cả 2144 trường hợp; khi trống 63 byte thì write ngủ

## W4

- Yêu cầu: HV6
- Điều kiện ban đầu: Buffer rỗng
- Các bước: 4 luồng ghi, mỗi luồng 3000 gói dài 8 đến 64 byte, một luồng đọc và tách gói
- Kết quả mong đợi: Các gói không bị xen kẽ
- Tiêu chí đạt: Đủ 12000 gói, đúng nội dung và thứ tự

## N1

- Yêu cầu: HV7
- Điều kiện ban đầu: Buffer rỗng, sau đó đầy; mở O_NONBLOCK
- Các bước: Gọi read khi rỗng, write khi đầy
- Kết quả mong đợi: Trả về ngay, không ngủ
- Tiêu chí đạt: Trả -1, errno là EAGAIN

## N2

- Yêu cầu: HV8
- Điều kiện ban đầu: read đang ngủ, sau đó write đang ngủ
- Các bước: Gửi SIGUSR1, một lần không có và một lần có cờ SA_RESTART
- Kết quả mong đợi: Không có cờ thì báo EINTR, có cờ thì kernel tự gọi lại
- Tiêu chí đạt: Đúng cả hai trường hợp, dữ liệu không đổi

## N3

- Yêu cầu: HV9
- Điều kiện ban đầu: Buffer có một nửa dữ liệu
- Các bước: Gọi read, write với con trỏ NULL, địa chỉ kernel, trang PROT_NONE và vùng nhớ chỉ hợp lệ 20 byte đầu
- Kết quả mong đợi: Báo lỗi
- Tiêu chí đạt: errno là EFAULT, dữ liệu trong buffer giữ nguyên

## P1

- Yêu cầu: HV10
- Điều kiện ban đầu: Buffer rỗng
- Các bước: Gọi poll khi rỗng, có 1 byte, đầy, trống 1 byte và khi đã đóng file ghi
- Kết quả mong đợi: Báo POLLIN khi có dữ liệu, POLLOUT khi còn chỗ
- Tiêu chí đạt: Kết quả đúng ở từng bước

## P2

- Yêu cầu: HV10
- Điều kiện ban đầu: poll đang ngủ
- Các bước: Ghi 1 byte; đọc bớt khi đầy; đóng file ghi cuối cùng
- Kết quả mong đợi: poll thức dậy
- Tiêu chí đạt: Nhận lần lượt POLLIN, POLLOUT, POLLHUP trong vòng 5 giây

## C1

- Yêu cầu: DD2
- Điều kiện ban đầu: Một luồng đang ngủ trong read hoặc write
- Các bước: Luồng khác gọi read, write, poll, open, close
- Kết quả mong đợi: Các lời gọi chạy bình thường
- Tiêu chí đạt: Không lời gọi nào bị treo

## C2

- Yêu cầu: DD1, HV2, HV5
- Điều kiện ban đầu: 8 luồng cùng ngủ trong read, sau đó trong write
- Các bước: Mỗi lần chỉ cấp đủ dữ liệu hoặc chỗ trống cho một luồng, làm 5 vòng
- Kết quả mong đợi: Một luồng chạy tiếp, các luồng còn lại ngủ
- Tiêu chí đạt: Mỗi lần có đúng 1 luồng hoàn thành

## C3

- Yêu cầu: DD1, HV6, KT1
- Điều kiện ban đầu: Buffer rỗng
- Các bước: 4 luồng ghi và 4 luồng đọc trên sbpipe0 trong 65 giây, đồng thời một cặp đọc ghi trên sbpipe1
- Kết quả mong đợi: Không mất, không trùng, không trộn dữ liệu
- Tiêu chí đạt: Số gói đọc bằng số gói ghi, mỗi gói nhận đúng một lần

## C4

- Yêu cầu: DD1, HV8
- Điều kiện ban đầu: Buffer rỗng
- Các bước: Giống C3 nhưng chạy 10 giây và liên tục gửi SIGUSR1 vào các luồng
- Kết quả mong đợi: Giống C3
- Tiêu chí đạt: Giống C3, có ít nhất một lời gọi bị ngắt

## L1

- Yêu cầu: HV11
- Điều kiện ban đầu: Đang mở /dev/sbpipe0
- Các bước: Gọi rmmod
- Kết quả mong đợi: rmmod báo lỗi
- Tiêu chí đạt: Module và file thiết bị vẫn còn

## L2

- Yêu cầu: HV11
- Điều kiện ban đầu: Đã đóng hết file
- Các bước: Gọi rmmod
- Kết quả mong đợi: Gỡ được module
- Tiêu chí đạt: Không còn sbpipe trong /dev, /sys/class, /proc/devices, /proc/modules

## L3

- Yêu cầu: HV11
- Điều kiện ban đầu: Chưa nạp module
- Các bước: Nạp và gỡ 20 lần, để lại dữ liệu trong buffer trước khi gỡ
- Kết quả mong đợi: Không rò rỉ bộ nhớ
- Tiêu chí đạt: Gỡ sạch cả 20 lần, kmemleak không báo gì

## K1

- Yêu cầu: DD2, DD3
- Điều kiện ban đầu: Đã chạy xong các test
- Các bước: Tìm trong dmesg từ lúc bắt đầu chạy test
- Kết quả mong đợi: Không có lỗi
- Tiêu chí đạt: Không có dòng BUG, WARNING, oops hay cảnh báo của lockdep, KASAN

## Đối chiếu yêu cầu

| Mã | Yêu cầu | Test case |
|---|---|---|
| HV1 | read() khi có dữ liệu | R1 |
| HV2 | read() khi buffer rỗng, vẫn còn tiến trình ghi | R2, C2 |
| HV3 | read() khi buffer rỗng, không còn tiến trình ghi | R3 |
| HV4 | write() khi còn chỗ trống | R1, W1 |
| HV5 | write() khi buffer đầy | W2, C2 |
| HV6 | write() tối đa 64 byte không bị xen kẽ | R1, W3, W4, C3 |
| HV7 | O_NONBLOCK trả về -EAGAIN | R1, N1 |
| HV8 | Đang ngủ thì nhận tín hiệu, trả về -ERESTARTSYS | N2, C4 |
| HV9 | Con trỏ user không hợp lệ, trả về -EFAULT | N3 |
| HV10 | poll() | R1, P1, P2 |
| HV11 | rmmod khi còn file mở và sau khi đóng hết file | L1, L2, L3 |
| DD1 | Mỗi byte được đọc đúng một lần | C2, C3, C4 |
| DD2 | Không ngủ khi giữ spinlock hoặc giữ lock mà phía đánh thức cần | C1, K1 |
| DD3 | dmesg không có oops, BUG, WARNING | K1 |
| CT1 | Một module sbpipe.ko | S1 |
| CT2 | Hai thiết bị được tạo tự động | S1 |
| CT3 | Ring buffer, lock, wait queue riêng; tham số capacity | S1, S3, S4 |
| CT4 | stream_open(), lseek() trả về ESPIPE | S2 |
| KT1 | Stress test ít nhất 4 luồng ghi, 4 luồng đọc, 60 giây | C3 |
| KT2 | Phát hiện được lỗi trên driver cố ý làm sai | `qemu/mutants.sh` |
