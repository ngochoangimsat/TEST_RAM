# RamTest Open

Ứng dụng C++17 Win32 kiểm tra và chẩn đoán RAM offline cho Windows x64 (GUI, CLI và xuất báo cáo HTML).

## Tính năng chính
- Thu thập thông tin CPU, RAM, SMBIOS (Type 2/3/17/20) và nhật ký WHEA ECC trong khoảng thời gian chạy test.
- Hỗ trợ cấp phát **AWE / Lock Pages in Memory** (địa chỉ vật lý) hoặc **VirtualAlloc** (chế độ thường).
- 10 nhóm bài test RAM (Address walking 1/0, Own address, Moving inversions 0/1, 8-bit, random, 64-bit, Block move, Random sequence, Modulo 20 & coupling, Bit fade) với kernel SSE2/AVX2 non-temporal.
- Xuất báo cáo HTML kèm thống kê đầy đủ theo test, trang 4KB, DIMM, bit và chip (độc lập với giới hạn 500 dòng chi tiết).

## Build & Chạy test tự động

Yêu cầu: Visual Studio 2022/2026 Build Tools (Desktop development with C++).

```bat
REM Build Release + chạy bộ unit test
build.bat Release test

REM Build Debug
build.bat Debug

REM Dọn sạch build/dist rồi build Release + test
build.bat clean Release test
```

Hoặc dùng CMake Presets:

```bat
cmake --preset windows-release
cmake --build --preset release
ctest --preset test-release
```

Sản phẩm biên dịch được đặt trong `dist\<Config>\RamTestOpen.exe`.

## Chế độ CLI & Mã thoát (Exit Code)

```bat
dist\Release\RamTestOpen.exe --cli --mb 1024 --passes 1 --turbo
```

- `0`: Thành công, không phát hiện lỗi.
- `1`: Phát hiện lỗi RAM.
- `2`: Lỗi cấp phát bộ nhớ (`AllocationFailed`).
- `3`: Bị hủy bởi người dùng (`Cancelled`).
- `4`: Cấu hình không hợp lệ (`InvalidConfig`).
- `5`: Lỗi phần cứng nghiêm trọng từ WHEA (`UncorrectableHardwareError`).
- `6`: Cảnh báo phần cứng có sự kiện ECC trong WHEA (`HardwareEventsFound`).
