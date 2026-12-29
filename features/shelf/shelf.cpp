#include "shelf.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>

std::vector<std::wstring> g_shelf;

namespace {

void (*g_onDrag)(bool);
bool (*g_enabled)();

class DropTarget : public IDropTarget {
    bool accept_ = false;

    void Effect(DWORD* effect) {
        *effect = accept_ && (*effect & DROPEFFECT_COPY) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    }

public:
    // objek statis, jadi tidak pernah dihapus
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id == IID_IUnknown || id == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        FORMATETC format = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        accept_ = g_enabled() && data->QueryGetData(&format) == S_OK;
        if (accept_) g_onDrag(true);
        Effect(effect);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        Effect(effect);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        g_onDrag(false);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        Effect(effect);
        FORMATETC format = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medium = {};
        if (accept_ && SUCCEEDED(data->GetData(&format, &medium))) {
            HDROP drop = static_cast<HDROP>(medium.hGlobal);
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count; ++i) {
                std::wstring path(DragQueryFileW(drop, i, nullptr, 0) + 1, L'\0');
                path.resize(DragQueryFileW(drop, i, &path[0], static_cast<UINT>(path.size())));
                if (std::find(g_shelf.begin(), g_shelf.end(), path) != g_shelf.end()) continue;
                if (g_shelf.size() == kShelfMax) g_shelf.erase(g_shelf.begin());  // buang yang terlama
                g_shelf.push_back(path);
            }
            ReleaseStgMedium(&medium);
        }
        g_onDrag(false);
        return S_OK;
    }
} g_dropTarget;

}  // namespace

void ShelfRegister(HWND hwnd, void (*onDrag)(bool), bool (*enabled)()) {
    g_onDrag = onDrag;
    g_enabled = enabled;
    RegisterDragDrop(hwnd, &g_dropTarget);
}

void ShelfUnregister(HWND hwnd) { RevokeDragDrop(hwnd); }

void ShelfDragOut(HWND hwnd, const std::wstring& path) {
    PIDLIST_ABSOLUTE id = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &id, 0, nullptr))) return;
    IShellItemArray* items = nullptr;
    PCIDLIST_ABSOLUTE list[] = { id };
    if (SUCCEEDED(SHCreateShellItemArrayFromIDLists(1, list, &items))) {
        IDataObject* data = nullptr;
        if (SUCCEEDED(items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) {
            DWORD effect = 0;
            // hanya salin, supaya file asli tidak pernah hilang
            SHDoDragDrop(hwnd, data, nullptr, DROPEFFECT_COPY, &effect);
            data->Release();
        }
        items->Release();
    }
    CoTaskMemFree(id);
}