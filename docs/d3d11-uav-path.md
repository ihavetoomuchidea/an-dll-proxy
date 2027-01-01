# Nhánh D3D11: sửa `CreateUnorderedAccessView` thay vì đuổi theo SM6

## Vì sao nhánh này đúng

Crash của Silver Palace nằm ở `Runtime/Windows/D3D11RHI/Private/D3D11UAV.cpp:112`.
Điều đó chứng minh **engine đã chạy D3D11 RHI với shader platform SM5** — nó không cần
SM6 để render. Nó chỉ chết ở đúng một call: `CreateUnorderedAccessView` trả `E_INVALIDARG`.

Trong khi đó D3D12+SM6 trên Intel HD 5500 (Broadwell, FL 11_1) là bất khả thi:
driver báo `D3D_FEATURE_SHADER_MODEL = 5.1` và từ chối DXIL SM6 ở tầng DDI.

## `E_INVALIDARG` từ `CreateUnorderedAccessView` — 8 nguyên nhân thật

`ID3D11Device::CreateUnorderedAccessView` chỉ trả `E_INVALIDARG` khi **desc không hợp lệ
với resource**. Danh sách đầy đủ, xếp theo mức độ hay gặp trên driver Intel cũ:

| # | Nguyên nhân | Kiểm tra bằng |
|---|---|---|
| 1 | Resource thiếu `D3D11_BIND_UNORDERED_ACCESS` trong `BindFlags` lúc tạo | `GetResource().GetDesc().BindFlags` |
| 2 | Buffer: `StructureByteStride == 0` và **không** có `D3D11_BUFFER_UAV_FLAG_RAW` | `D3D11_BUFFER_DESC` |
| 3 | UAV format khác "format family" của resource (view trên `R32_TYPELESS` là OK, view chéo family là không) | `D3D11_UAV_DESC.Format` vs resource `Format` |
| 4 | Texture có `SampleDesc.Count > 1` (MSAA **không** hỗ trợ UAV) | `D3D11_TEXTURE2D_DESC.SampleDesc` |
| 5 | Resource tạo với `D3D11_BIND_DEPTH_STENCIL` | `BindFlags` |
| 6 | `FirstElementNumLocations > 0` trên buffer không phải append/consume | `D3D11_BUFFER_UAV_FLAG_APPEND` |
| 7 | Format cần `TypedUAVLoadAdditionalFormats` mà driver không báo (FL 11_0/11_1 optional) | `D3D11_FEATURE_D3D11_OPTIONS` |
| 8 | Resource tạo bằng deferred context với flag khác lúc bind | `D3D11_CREATE_DEVICE_*` |

Chỉ có **#1, #2** là sửa được bằng wrapper (thêm flag vào lúc **tạo** resource).
**#3, #4, #7** là giới hạn driver — phải đổi sang format/buffer khác hoặc bỏ feature đó.

## Kiến trúc: proxy `d3d11.dll`

Cùng khuôn với proxy `d3d12.dll` hiện có, thêm 2 hook bắt buộc:

```text
CreateBuffer / CreateTexture1D/2D/3D   <- hook để BƠM D3D11_BIND_UNORDERED_ACCESS
CreateUnorderedAccessView              <- hook để ĐOÁN + LOG desc khi fail
```

### Bước 1 — chỉ chẩn đoán (không sửa gì)

Hook `CreateUnorderedAccessView`, khi `FAILED(hr)`:
- log `D3D11_UAV_DIMENSION` (buffer / texture2D / texture1D / texture3D ...)
- log toàn bộ field của desc tương ứng (Format, FirstElement, NumElements, Flags, ...)
- gọi `pResource->GetDesc()` → log `BindFlags`, `Usage`, `CPUAccessFlags`, `MiscFlags`,
  `StructureByteStride`, `Format`, `SampleDesc`
- log feature support: `CheckFormatSupport(format)` → xem `D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW`

Chạy 1 lần là biết chính xác nguyên nhân nào trong 8 cái trên.

### Bước 2 — sửa (chỉ khi nguyên nhân là #1 hoặc #2)

- **#1**: hook `CreateBuffer`/`CreateTexture2D`; nếu resource có `MiscFlags` hoặc `BindFlags`
  gợi ý nó sẽ dùng làm UAV (ví dụ `D3D11_RESOURCE_MISC_BUFFER_STRUCTURED` + usage default),
  thêm `D3D11_BIND_UNORDERED_ACCESS` **trước khi** resource được tạo. Không thể thêm sau.
- **#2**: nếu `StructureByteStride == 0` và có `NumElements`, set
  `MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS` và `StructureByteStride = 4`.

Cả hai đều phải làm **ở thời điểm tạo resource**, không phải ở thời điểm tạo view —
đó là lý do chỉ hook `CreateUnorderedAccessView` là không đủ.

## Việc cần làm trước khi code

Lấy `d3d12_proxy.log` từ lần chạy gần nhất để xác nhận **engine có chạm `d3d12.dll` không**:

- Không có dòng `D3D12CreateDevice called:` → engine chọn D3D11 trước khi chạm D3D12.
  Proxy `d3d12.dll` vô can, đúng như hiện tượng. Đi nhánh `d3d11.dll`.
- Có `D3D12CreateDevice called:` + `DEVICE DOWNGRADED` → engine thử D3D12, fail, rồi
  fallback D3D11. Vẫn phải sửa nhánh D3D11, nhưng có thêm lựa chọn `ForceWARP=1`.

## Ghi chú về driver

Driver Intel 20.19.15.5171 là bản legacy từ 2015 (WDDM 2.0). Có bản driver mới hơn cho
Broadwell (dòng 20.19.15.5xxx về sau, hoặc driver OEM của Acer). Cập nhật driver là việc
rẻ nhất và có thể tự sửa nguyên nhân **#7**. Nên làm trước khi viết wrapper.
