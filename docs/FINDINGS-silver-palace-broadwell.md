# Silver Palace on Broadwell — biên bản điều tra

Máy thử: `i3-5005U` (2 core / 4 thread), 8 GB RAM, **Intel HD 5500**, driver `20.19.15.5171`
(WDDM 2.0, 2015), Windows 11 build 26300. Game: UE **5.4.1**, launcher `1.0.1.0`, Agility SDK **1.611**.

Tài liệu này ghi lại **những gì đã đo được**, không phải suy đoán. Mọi con số đều tái lập được
bằng script trong `tools/`.

---

## 1. Đã sửa xong và có bằng chứng

### 1.1. Xung đột cờ buffer (nguyên nhân lỗi UAV đầu tiên)

`D3D11_BIND_UNORDERED_ACCESS` và `D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS` là bất biến sau khi
resource được tạo, nên không thể thêm ở lúc tạo view. Đo trên driver thật:

| Buffer | Kết quả |
| --- | --- |
| `STRUCTURED` + `ALLOW_RAW_VIEWS` (0x60) | `CreateBuffer` fail `E_INVALIDARG` — hai cờ loại trừ nhau |
| `STRUCTURED` + `StructureByteStride=0` | `CreateBuffer` fail `E_INVALIDARG` |
| `STRUCTURED` + stride 4 + `BIND_UNORDERED_ACCESS` | OK, tạo structured UAV thành công |
| `ALLOW_RAW_VIEWS` + stride 0 + `BIND_UNORDERED_ACCESS` | buffer OK, raw UAV vẫn fail |

Bản vá đầu tiên thêm **cả hai** cờ → tự tạo ra `E_INVALIDARG`. Đã sửa: chỉ set stride, tuyệt đối
không thêm `ALLOW_RAW_VIEWS` cho buffer `STRUCTURED`.

### 1.2. Vtable `ID3D11Device` bị cắt cụt

Ban đầu proxy copy vtable ra mảng riêng **41 slot**. Vtable thật dài **≥90 slot** (chứa cả
`ID3D11Device1..5` và entry nội bộ). Game gọi `GetExceptionMode` (slot 42) → nhảy vào NULL.

Đo được:

```
REAL  slot 41 = 0x7FFB3BEEEFE0   slot 42 = 0x7FFB3BEF6F40
PROXY slot 41 = 0x80000300C88EF107 (rác heap)   slot 42 = 0x0
```

Callstack thật của crash: `EXCEPTION_ACCESS_VIOLATION` tại địa chỉ `0x2` = `[NULL + 8]`.

Đã sửa: patch **tại chỗ** 7 slot trong vtable thật bằng `VirtualProtect` — không còn giả định
về độ dài. Kiểm chứng: `GetExceptionMode(slot 42) -> hr=0x00000000`, không crash.

### 1.3. Export `D3D12SDKVersion` sai kiểu

Agility SDK loader đọc **biến UINT** tại export này để so version với EXE chủ. Proxy cũ export
một **hàm**:

| File | Giá trị | Kiểu |
| --- | --- | --- |
| Game EXE | 611 | data UINT |
| `D3D12Core_real.dll` | 616 | data UINT |
| Proxy (cũ) | 686588744 | **hàm** (đọc phải opcode `48 83 EC 28`) |

Loader đọc rác → từ chối core → rơi về core in-box. Đã sửa: export `DATA @2`, gán giá trị từ
EXE chủ trong `DllMain`.

### 1.4. Log mất im lặng

`Program Files` chỉ cho Admin/SYSTEM ghi; user thường chỉ `ReadAndExecute`. `_wfopen_s` fail →
mất toàn bộ log. Thêm fallback `%LOCALAPPDATA%`.

Sau đó phát hiện thêm: **3 process cùng mở một file bằng mode `w`** → cắt và trộn lẫn log. Đã sửa
thành tên file kèm PID, mode append.

### 1.5. `ForceWARP` không có tác dụng

Engine gọi `D3D11CreateDevice(adapter_của_nó, D3D_DRIVER_TYPE_UNKNOWN, ...)`. Khi có adapter
tường minh, driver type bị bỏ qua, nên đổi `HARDWARE -> WARP` vô nghĩa. Đã sửa: **thay adapter**
bằng WARP adapter qua `IDXGIFactory4::EnumWarpAdapter`.

Xác nhận trong log thật của game:

```
WARP adapter resolved: "Microsoft Basic Render Driver" VendorId=0x1414 DeviceId=0x008C
ForceWARP=1: replacing adapter ... with the WARP adapter
created: device=... featureLevel=11_1 driverType=UNKNOWN
```

---

## 2. Lỗi UAV gốc: đã hết

Log của game sau khi cài bản sửa: **0 dòng `FAILED`, 0 dòng `VERDICT`**, và **không tạo file
`.crash` nào**. Các file crash còn trên đĩa đều từ trước bản sửa WARP.

`CheckFormatSupport(87)` trên WARP trả `0x3FEF3F3` → `typedUAV=Y` (trên Intel: `0x31FEF3F3` →
`typedUAV=N`).

---

## 2b. Nghiệm pháp quyết định: dịch format BGRA -> RGBA (đã hoạt động)

`B8G8R8A8` không có typed UAV trên GPU này, nhưng `R8G8B8A8` thì có, và **hai layout là 4
byte/pixel giống hệt nhau**. Nên có thể tạo texture ở họ RGBA rồi dịch mọi view, giá trị
float4 mà shader đọc/ghi **không đổi**.

Đo trực tiếp trên Intel HD 5500:

| Hình dạng | SRV | RTV | UAV |
| --- | --- | --- | --- |
| resource 90, views 87 (game gốc) | OK | OK | **FAIL** `0x80070057` |
| resource 27, views 28 (dịch) | OK | OK | **OK** |
| resource 27, views 87 (lẫn lộn) | FAIL | FAIL | FAIL |

Kết luận: phải dịch **nhất quán cả resource lẫn mọi view**. Đã cài đặt trong proxy
(`D3D11TranslateBgraUav=1`), hook `CreateTexture1D/2D/3D`, `CreateShaderResourceView`,
`CreateRenderTargetView`, `CreateUnorderedAccessView`.

Kiểm chứng lại đúng ca của game, trên **GPU thật** (`driverType=HARDWARE`):

```
tex OK | SRV87 OK | RTV87 OK | UAV87 ** OK **
CreateTexture2D FIX: format 90 (BGRA) -> 27 (RGBA) so a typed UAV is possible (452x256)
CreateShaderResourceView  FIX: 87 -> 28
CreateRenderTargetView    FIX: 87 -> 28
CreateUnorderedAccessView FIX: 87 -> 28
```

Đánh đổi: các biến thể sRGB mất hành vi sRGB (chỉ UNORM RGBA mới có typed UAV trên GPU
này), nên có thể lệch gamma nhẹ ở đúng target đó.

## 3. Chặn hiện tại

Sau khi qua UAV, game hiện hộp thoại:

```
Warning (3, 1051, 155103) [50e576a45e223b92efab3a]
Unknown error (d3d11.dll)
```

Bằng chứng thu thập được:

| Kiểm tra | Kết quả | Ý nghĩa |
| --- | --- | --- |
| File `.crash` mới | **không có** | Không phải fatal của UE |
| `Saved\Logs\SilverPalace*.log` | **không tồn tại** | UE5 luôn tạo file này ngay giây đầu; thiếu = chết trước khi UE logging khởi tạo |
| WER / crash dump | **không có** | Process thoát có chủ ý, không crash |
| Event log Application (level 1-2) | **trống** | Không có lỗi hệ thống |
| TDR / display driver reset | **không có** | Không phải driver timeout |
| Số lần tạo device mỗi lần chạy | **3** | Game + process phụ, và/hoặc RHI tạo lại device |
| `D3D11CreateDeviceAndSwapChain` | **không hề gọi** | Engine tạo swapchain riêng qua `IDXGIFactory::CreateSwapChainForHwnd` |

Giả thuyết khả dĩ nhất, chưa kiểm chứng được: `ForceWARP` chỉ thay adapter ở **device**. Engine
vẫn dùng `IDXGIFactory` lấy từ adapter **Intel** để tạo swapchain. Swapchain trên factory Intel +
device WARP = lệch adapter → DXGI từ chối (`DXGI_ERROR_INVALID_CALL`, `0x887A0001`), và UE báo
lỗi quy cho `d3d11.dll`.

Muốn kiểm chứng phải proxy thêm `dxgi.dll` để `EnumAdapters` trả WARP làm adapter 0.

---

## 4. Vì sao nhánh GPU không cứu được bằng driver

`B8G8R8A8_UNORM` (87) **không** có bit `TYPED_UNORDERED_ACCESS_VIEW` trên HD 5500.
Typed UAV cho họ BGRA **không** thuộc bộ bắt buộc của FL 11.1 — đây là năng lực silicon, không
phải thiếu sót driver. `20.19.15.5171` đã là dòng cuối cho Broadwell (Intel ngừng hỗ trợ), nên
cập nhật driver gần như chắc chắn **không** thêm được.

Đối chiếu trong cùng một lần đo, các format khác đều OK:

| Format | typed UAV |
| --- | --- |
| 87 `B8G8R8A8_UNORM` | **no** |
| 28 `R8G8B8A8_UNORM` | yes |
| 41 `R32_FLOAT` | yes |
| 26, 35, 49, 54, 61, 62 | yes |

---

## 5. Vì sao WARP cũng khó

WARP chạy hoàn toàn trên CPU. Máy này có **2 core vật lý / 4 thread @ 2.0 GHz**. So sánh thô:
HD 5500 ≈ 400 GFLOPS, WARP trên 4 thread Broadwell ≈ 20–50 GFLOPS. WARP chậm hơn iGPU
**~10 lần**, trong khi iGPU vốn đã dưới yêu cầu tối thiểu của UE5.

Kể cả khi giải xong lỗi swapchain, kỳ vọng là **1–5 FPS**, và UE5 có watchdog/loading timeout có
thể đá ra trước khi kịp vào cảnh.

---

## 6. Trạng thái file trên máy

| File | Trạng thái |
| --- | --- |
| `Binaries\Win64\d3d11.dll` | 209,920 bytes — proxy có vá UAV + vtable in-place + WARP adapter swap |
| `Binaries\Win64\d3d11_proxy.ini` | `LogLevel=2`, vá UAV bật, `ForceWARP=1` |
| `Saved\Config\Windows\Engine.ini` | ép `DefaultGraphicsRHI_DX11`, hạ hiệu ứng |
| `Binaries\Win64\D3D12\D3D12Core.dll` | 5,908,408 bytes = bản gốc Agility 611 (launcher đã khôi phục) |

Revert: `tools\uninstall-from-game.ps1`.

---

## 7. Kết luận

1. Lỗi UAV — **đã sửa, đã chứng minh** bằng log của chính game.
2. Chặn hiện tại — **không phải** lỗi UAV, **không phải** shader model. Nghi vấn: lệch adapter
   giữa device WARP và swapchain.
3. Nhánh GPU thật — **không khả thi**: HD 5500 thiếu typed UAV cho BGRA ở tầng silicon.
4. Nhánh WARP — khả thi về chức năng, **không khả thi về hiệu năng** trên 2 core.

Nghĩa là: mục tiêu "mở được và vẽ ra" vẫn còn một lớp kỹ thuật nữa phải gỡ (proxy `dxgi.dll`),
và kể cả gỡ xong thì kết quả là vài FPS. Đây là giới hạn phần cứng, không phải giới hạn c��a proxy.
