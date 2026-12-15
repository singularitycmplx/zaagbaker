#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "ui/windows_file_drag.h"

int main() {
  if (FAILED(OleInitialize(nullptr))) return 1;
  GUID id{};
  wchar_t uuid[40]{};
  if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, uuid, 40)) return 2;
  const auto path = std::filesystem::temp_directory_path() / (std::wstring(L"ZAAGBAKER-\u00e9-") + uuid + L".wav");
  { std::ofstream file(path, std::ios::binary); if (!file) return 2; file << "test"; }
  IDataObject* data = nullptr;
  const HRESULT created = zaagbaker::ui::make_file_drag_data(path, &data);
  int result = 0;
  if (FAILED(created) || !data) result = 3;
  else {
    FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (FAILED(data->QueryGetData(&format)) || FAILED(data->GetData(&format, &medium))) result = 4;
    else {
      const HDROP drop = static_cast<HDROP>(medium.hGlobal);
      const UINT size = DragQueryFileW(drop, 0, nullptr, 0);
      std::vector<wchar_t> filename(size + 1);
      if (DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) != 1 ||
          DragQueryFileW(drop, 0, filename.data(), static_cast<UINT>(filename.size())) != size ||
          std::wstring(filename.data()) != path.wstring()) result = 5;
      ReleaseStgMedium(&medium);
    }
    data->Release();
  }
  std::filesystem::remove(path);
  OleUninitialize();
  return result;
}
