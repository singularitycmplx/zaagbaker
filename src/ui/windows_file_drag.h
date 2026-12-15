// Create a shell drag object that also exposes a standard Unicode file drop.
#pragma once

#include <windows.h>
#include <shlobj.h>
#include <cstring>
#include <filesystem>

namespace zaagbaker::ui {

inline HRESULT make_file_drag_data(const std::filesystem::path& path, IDataObject** result) {
  if (!result) return E_POINTER;
  *result = nullptr;
  PIDLIST_ABSOLUTE item = ILCreateFromPathW(path.c_str());
  if (!item) return E_FAIL;
  PIDLIST_ABSOLUTE parent = ILCloneFull(item);
  if (!parent) { CoTaskMemFree(item); return E_OUTOFMEMORY; }
  PCUITEMID_CHILD child = ILFindLastID(item);
  HRESULT hr = ILRemoveLastID(parent)
      ? SHCreateDataObject(parent, 1, &child, nullptr, IID_IDataObject, reinterpret_cast<void**>(result))
      : E_FAIL;
  CoTaskMemFree(parent);
  CoTaskMemFree(item);
  if (FAILED(hr)) return hr;

  const std::wstring filename = path.wstring();
  const SIZE_T bytes = sizeof(DROPFILES) + (filename.size() + 2) * sizeof(wchar_t);
  HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
  if (!memory) hr = E_OUTOFMEMORY;
  else if (auto* drop = static_cast<DROPFILES*>(GlobalLock(memory))) {
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(drop) + sizeof(DROPFILES), filename.c_str(),
                (filename.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(memory);
    FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = memory;
    hr = (*result)->SetData(&format, &medium, TRUE);
    if (FAILED(hr)) GlobalFree(memory);
  } else {
    GlobalFree(memory);
    hr = E_OUTOFMEMORY;
  }
  if (FAILED(hr)) { (*result)->Release(); *result = nullptr; }
  return hr;
}

}  // namespace zaagbaker::ui
