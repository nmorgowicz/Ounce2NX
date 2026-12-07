// Native Windows USB (MTP) helper for Ounce2NX (scripts/o2n_card.py).
// Uses Windows Portable Devices (WPD) COM APIs; links only standard system DLLs.
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <PortableDevice.h>
#include <PortableDeviceApi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{

std::string toUtf8(const std::wstring& w)
{
    if (w.empty()) {
        return {};
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
    return out;
}

void writeOut(const std::string& s)
{
    fwrite(s.data(), 1, s.size(), stdout);
}

void writeErr(const std::string& s)
{
    fwrite(s.data(), 1, s.size(), stderr);
    fputc('\n', stderr);
}

std::string hrText(HRESULT hr)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "0x%08lX", (unsigned long)hr);
    return buf;
}

std::vector<std::wstring> splitPath(const std::wstring& path)
{
    std::vector<std::wstring> parts;
    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && (path[i] == L'/' || path[i] == L'\\')) {
            i++;
        }
        size_t start = i;
        while (i < path.size() && path[i] != L'/' && path[i] != L'\\') {
            i++;
        }
        if (i > start) {
            std::wstring seg = path.substr(start, i - start);
            if (seg != L".") {
                parts.push_back(std::move(seg));
            }
        }
    }
    return parts;
}

HRESULT makeClientInfo(ComPtr<IPortableDeviceValues>& info, DWORD access)
{
    HRESULT hr = CoCreateInstance(CLSID_PortableDeviceValues, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&info));
    if (FAILED(hr)) {
        return hr;
    }
    info->SetStringValue(WPD_CLIENT_NAME, L"Ounce2NX");
    info->SetUnsignedIntegerValue(WPD_CLIENT_MAJOR_VERSION, 1);
    info->SetUnsignedIntegerValue(WPD_CLIENT_MINOR_VERSION, 0);
    info->SetUnsignedIntegerValue(WPD_CLIENT_REVISION, 0);
    info->SetUnsignedIntegerValue(WPD_CLIENT_SECURITY_QUALITY_OF_SERVICE, SECURITY_IMPERSONATION);
    info->SetUnsignedIntegerValue(WPD_CLIENT_DESIRED_ACCESS, access);
    return S_OK;
}

HRESULT openDevice(const std::wstring& deviceId, DWORD access, ComPtr<IPortableDevice>& dev,
                   ComPtr<IPortableDeviceContent>& content,
                   ComPtr<IPortableDeviceProperties>& props)
{
    HRESULT hr = CoCreateInstance(CLSID_PortableDeviceFTM, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dev));
    if (FAILED(hr)) {
        hr = CoCreateInstance(CLSID_PortableDevice, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dev));
    }
    if (FAILED(hr)) {
        return hr;
    }
    ComPtr<IPortableDeviceValues> info;
    hr = makeClientInfo(info, access);
    if (FAILED(hr)) {
        return hr;
    }
    hr = dev->Open(deviceId.c_str(), info.Get());
    if (FAILED(hr) && (access & GENERIC_WRITE)) {
        ComPtr<IPortableDeviceValues> roInfo;
        if (SUCCEEDED(makeClientInfo(roInfo, GENERIC_READ))) {
            hr = dev->Open(deviceId.c_str(), roInfo.Get());
        }
    }
    if (FAILED(hr)) {
        return hr;
    }
    hr = dev->Content(&content);
    if (FAILED(hr)) {
        return hr;
    }
    hr = content->Properties(&props);
    return hr;
}

std::wstring getStringProp(IPortableDeviceValues* vals, REFPROPERTYKEY key)
{
    if (!vals) {
        return {};
    }
    PWSTR raw = nullptr;
    if (SUCCEEDED(vals->GetStringValue(key, &raw)) && raw) {
        std::wstring out(raw);
        CoTaskMemFree(raw);
        return out;
    }
    return {};
}

struct ObjMeta
{
    std::wstring name;
    bool isDir = false;
    ULONGLONG size = 0;
    bool isStorage = false;
};

bool queryMeta(IPortableDeviceProperties* props, const std::wstring& objId, ObjMeta& out)
{
    ComPtr<IPortableDeviceKeyCollection> keys;
    if (FAILED(CoCreateInstance(CLSID_PortableDeviceKeyCollection, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&keys)))) {
        return false;
    }
    keys->Add(WPD_OBJECT_ORIGINAL_FILE_NAME);
    keys->Add(WPD_OBJECT_NAME);
    keys->Add(WPD_OBJECT_CONTENT_TYPE);
    keys->Add(WPD_OBJECT_SIZE);
    keys->Add(WPD_FUNCTIONAL_OBJECT_CATEGORY);
    keys->Add(WPD_STORAGE_DESCRIPTION);

    ComPtr<IPortableDeviceValues> vals;
    if (FAILED(props->GetValues(objId.c_str(), keys.Get(), &vals)) || !vals) {
        return false;
    }
    std::wstring orig = getStringProp(vals.Get(), WPD_OBJECT_ORIGINAL_FILE_NAME);
    std::wstring name = getStringProp(vals.Get(), WPD_OBJECT_NAME);
    std::wstring desc = getStringProp(vals.Get(), WPD_STORAGE_DESCRIPTION);
    out.name = !orig.empty() ? orig : (!name.empty() ? name : desc);

    GUID ctype = GUID_NULL;
    if (SUCCEEDED(vals->GetGuidValue(WPD_OBJECT_CONTENT_TYPE, &ctype))) {
        out.isDir = IsEqualGUID(ctype, WPD_CONTENT_TYPE_FOLDER) ||
                    IsEqualGUID(ctype, WPD_CONTENT_TYPE_FUNCTIONAL_OBJECT);
    }
    GUID fcat = GUID_NULL;
    if (SUCCEEDED(vals->GetGuidValue(WPD_FUNCTIONAL_OBJECT_CATEGORY, &fcat))) {
        if (IsEqualGUID(fcat, WPD_FUNCTIONAL_CATEGORY_STORAGE)) {
            out.isStorage = true;
            out.isDir = true;
        }
    }
    ULONGLONG sz = 0;
    if (SUCCEEDED(vals->GetUnsignedLargeIntegerValue(WPD_OBJECT_SIZE, &sz))) {
        out.size = sz;
    }
    return true;
}

std::vector<std::wstring> enumChildren(IPortableDeviceContent* content, const std::wstring& parentId)
{
    std::vector<std::wstring> out;
    ComPtr<IEnumPortableDeviceObjectIDs> enumerator;
    if (FAILED(content->EnumObjects(0, parentId.c_str(), nullptr, &enumerator)) || !enumerator) {
        return out;
    }
    PWSTR batch[64];
    ULONG fetched = 0;
    while (SUCCEEDED(enumerator->Next(64, batch, &fetched)) && fetched > 0) {
        for (ULONG i = 0; i < fetched; i++) {
            if (batch[i]) {
                out.emplace_back(batch[i]);
                CoTaskMemFree(batch[i]);
            }
        }
        fetched = 0;
    }
    return out;
}

std::wstring findChild(IPortableDeviceContent* content, IPortableDeviceProperties* props,
                       const std::wstring& parentId, const std::wstring& targetName)
{
    for (const auto& cid : enumChildren(content, parentId)) {
        ObjMeta m;
        if (queryMeta(props, cid, m) && _wcsicmp(m.name.c_str(), targetName.c_str()) == 0) {
            return cid;
        }
    }
    return {};
}

std::wstring resolvePath(IPortableDeviceContent* content, IPortableDeviceProperties* props,
                         const std::wstring& storageId, const std::wstring& path)
{
    std::wstring cur = storageId;
    for (const auto& seg : splitPath(path)) {
        cur = findChild(content, props, cur, seg);
        if (cur.empty()) {
            return {};
        }
    }
    return cur;
}

HRESULT deleteObject(IPortableDeviceContent* content, const std::wstring& objId)
{
    ComPtr<IPortableDevicePropVariantCollection> list;
    HRESULT hr = CoCreateInstance(CLSID_PortableDevicePropVariantCollection, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list));
    if (FAILED(hr)) {
        return hr;
    }
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_LPWSTR;
    pv.pwszVal = (LPWSTR)CoTaskMemAlloc((objId.size() + 1) * sizeof(wchar_t));
    if (!pv.pwszVal) {
        return E_OUTOFMEMORY;
    }
    memcpy(pv.pwszVal, objId.c_str(), (objId.size() + 1) * sizeof(wchar_t));
    hr = list->Add(&pv);
    PropVariantClear(&pv);
    if (FAILED(hr)) {
        return hr;
    }
    return content->Delete(PORTABLE_DEVICE_DELETE_NO_RECURSION, list.Get(), nullptr);
}

int cmdStorages()
{
    ComPtr<IPortableDeviceManager> mgr;
    HRESULT hr = CoCreateInstance(CLSID_PortableDeviceManager, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&mgr));
    if (FAILED(hr)) {
        writeErr("cannot create PortableDeviceManager: " + hrText(hr));
        return 1;
    }
    DWORD count = 0;
    hr = mgr->GetDevices(nullptr, &count);
    if (FAILED(hr) || count == 0) {
        return 0;
    }
    std::vector<PWSTR> ids(count, nullptr);
    hr = mgr->GetDevices(ids.data(), &count);
    if (FAILED(hr)) {
        return 0;
    }
    for (DWORD i = 0; i < count; i++) {
        if (!ids[i]) {
            continue;
        }
        std::wstring devId(ids[i]);
        CoTaskMemFree(ids[i]);

        std::wstring devName;
        DWORD nameLen = 0;
        if (SUCCEEDED(mgr->GetDeviceFriendlyName(devId.c_str(), nullptr, &nameLen)) && nameLen > 0) {
            std::wstring buf(nameLen, L'\0');
            if (SUCCEEDED(mgr->GetDeviceFriendlyName(devId.c_str(), buf.data(), &nameLen))) {
                if (!buf.empty() && buf.back() == L'\0') {
                    buf.pop_back();
                }
                devName = buf;
            }
        }

        ComPtr<IPortableDevice> dev;
        ComPtr<IPortableDeviceContent> content;
        ComPtr<IPortableDeviceProperties> props;
        if (FAILED(openDevice(devId, GENERIC_READ, dev, content, props))) {
            continue;
        }
        for (const auto& cid : enumChildren(content.Get(), WPD_DEVICE_OBJECT_ID)) {
            ObjMeta m;
            if (!queryMeta(props.Get(), cid, m) || !m.isStorage) {
                continue;
            }
            std::wstring label = devName.empty() ? m.name
                                                 : (m.name.empty() ? devName : (devName + L" / " + m.name));
            for (wchar_t& ch : label) {
                if (ch == L'\t' || ch == L'\r' || ch == L'\n') {
                    ch = L' ';
                }
            }
            writeOut(toUtf8(devId) + "\t" + toUtf8(cid) + "\t" + toUtf8(label) + "\n");
        }
    }
    return 0;
}

int cmdInfo(const std::wstring& devId, const std::wstring& sid, const std::wstring& path)
{
    ComPtr<IPortableDevice> dev;
    ComPtr<IPortableDeviceContent> content;
    ComPtr<IPortableDeviceProperties> props;
    HRESULT hr = openDevice(devId, GENERIC_READ, dev, content, props);
    if (FAILED(hr)) {
        writeErr("open device failed: " + hrText(hr));
        return 1;
    }
    auto segs = splitPath(path);
    if (segs.empty()) {
        writeOut("dir 0\n");
        return 0;
    }
    std::wstring objId = resolvePath(content.Get(), props.Get(), sid, path);
    if (objId.empty()) {
        return 2;
    }
    ObjMeta m;
    if (!queryMeta(props.Get(), objId, m)) {
        return 2;
    }
    if (m.isDir) {
        writeOut("dir 0\n");
    } else {
        writeOut("file " + std::to_string(m.size) + "\n");
    }
    return 0;
}

int cmdList(const std::wstring& devId, const std::wstring& sid, const std::wstring& path)
{
    ComPtr<IPortableDevice> dev;
    ComPtr<IPortableDeviceContent> content;
    ComPtr<IPortableDeviceProperties> props;
    HRESULT hr = openDevice(devId, GENERIC_READ, dev, content, props);
    if (FAILED(hr)) {
        writeErr("open device failed: " + hrText(hr));
        return 1;
    }
    std::wstring dirId = resolvePath(content.Get(), props.Get(), sid, path);
    if (dirId.empty()) {
        return 2;
    }
    for (const auto& cid : enumChildren(content.Get(), dirId)) {
        ObjMeta m;
        if (queryMeta(props.Get(), cid, m) && !m.name.empty()) {
            writeOut(toUtf8(m.name) + "\n");
        }
    }
    return 0;
}

int cmdMkdir(const std::wstring& devId, const std::wstring& sid, const std::wstring& path)
{
    ComPtr<IPortableDevice> dev;
    ComPtr<IPortableDeviceContent> content;
    ComPtr<IPortableDeviceProperties> props;
    HRESULT hr = openDevice(devId, GENERIC_READ | GENERIC_WRITE, dev, content, props);
    if (FAILED(hr)) {
        writeErr("open device failed: " + hrText(hr));
        return 1;
    }
    std::wstring cur = sid;
    for (const auto& seg : splitPath(path)) {
        std::wstring next = findChild(content.Get(), props.Get(), cur, seg);
        if (!next.empty()) {
            cur = next;
            continue;
        }
        ComPtr<IPortableDeviceValues> vals;
        hr = CoCreateInstance(CLSID_PortableDeviceValues, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&vals));
        if (FAILED(hr)) {
            writeErr("mkdir values failed: " + hrText(hr));
            return 1;
        }
        vals->SetStringValue(WPD_OBJECT_PARENT_ID, cur.c_str());
        vals->SetStringValue(WPD_OBJECT_NAME, seg.c_str());
        vals->SetStringValue(WPD_OBJECT_ORIGINAL_FILE_NAME, seg.c_str());
        vals->SetGuidValue(WPD_OBJECT_CONTENT_TYPE, WPD_CONTENT_TYPE_FOLDER);
        vals->SetGuidValue(WPD_OBJECT_FORMAT, WPD_OBJECT_FORMAT_PROPERTIES_ONLY);
        PWSTR newId = nullptr;
        hr = content->CreateObjectWithPropertiesOnly(vals.Get(), &newId);
        if (FAILED(hr) || !newId) {
            // Re-check in case another call or the device created it concurrently.
            next = findChild(content.Get(), props.Get(), cur, seg);
            if (next.empty()) {
                writeErr("mkdir failed for " + toUtf8(seg) + ": " + hrText(hr));
                return 1;
            }
            cur = next;
        } else {
            cur = newId;
            CoTaskMemFree(newId);
        }
    }
    return 0;
}

int cmdGet(const std::wstring& devId, const std::wstring& sid, const std::wstring& path,
           const std::wstring& localPath)
{
    ComPtr<IPortableDevice> dev;
    ComPtr<IPortableDeviceContent> content;
    ComPtr<IPortableDeviceProperties> props;
    HRESULT hr = openDevice(devId, GENERIC_READ, dev, content, props);
    if (FAILED(hr)) {
        writeErr("open device failed: " + hrText(hr));
        return 1;
    }
    std::wstring objId = resolvePath(content.Get(), props.Get(), sid, path);
    if (objId.empty()) {
        writeErr("not found: " + toUtf8(path));
        return 2;
    }
    ComPtr<IPortableDeviceResources> res;
    hr = content->Transfer(&res);
    if (FAILED(hr)) {
        writeErr("transfer init failed: " + hrText(hr));
        return 1;
    }
    ComPtr<IStream> stream;
    DWORD optBuf = 0;
    hr = res->GetStream(objId.c_str(), WPD_RESOURCE_DEFAULT, STGM_READ, &optBuf, &stream);
    if (FAILED(hr) || !stream) {
        writeErr("open MTP stream failed: " + hrText(hr));
        return 1;
    }
    HANDLE hFile = CreateFileW(localPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        writeErr("cannot create local file: " + toUtf8(localPath));
        return 1;
    }
    DWORD bufSize = std::max<DWORD>(optBuf ? optBuf : (1u << 20), 1u << 18);
    bufSize = std::min<DWORD>(bufSize, 4u << 20);
    std::vector<BYTE> buf(bufSize);
    for (;;) {
        ULONG got = 0;
        hr = stream->Read(buf.data(), (ULONG)buf.size(), &got);
        if (FAILED(hr)) {
            CloseHandle(hFile);
            writeErr("read MTP stream failed: " + hrText(hr));
            return 1;
        }
        if (got == 0) {
            break;
        }
        DWORD written = 0;
        if (!WriteFile(hFile, buf.data(), got, &written, nullptr) || written != got) {
            CloseHandle(hFile);
            writeErr("write local file failed");
            return 1;
        }
    }
    CloseHandle(hFile);
    return 0;
}

int cmdPut(const std::wstring& devId, const std::wstring& sid, const std::wstring& localPath,
           const std::wstring& path)
{
    auto segs = splitPath(path);
    if (segs.empty()) {
        writeErr("invalid target path");
        return 1;
    }
    std::wstring fileName = segs.back();
    segs.pop_back();

    HANDLE hFile = CreateFileW(localPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        writeErr("cannot open local file: " + toUtf8(localPath));
        return 1;
    }
    LARGE_INTEGER fsize{};
    if (!GetFileSizeEx(hFile, &fsize)) {
        CloseHandle(hFile);
        writeErr("cannot stat local file");
        return 1;
    }

    ComPtr<IPortableDevice> dev;
    ComPtr<IPortableDeviceContent> content;
    ComPtr<IPortableDeviceProperties> props;
    HRESULT hr = openDevice(devId, GENERIC_READ | GENERIC_WRITE, dev, content, props);
    if (FAILED(hr)) {
        CloseHandle(hFile);
        writeErr("open device failed: " + hrText(hr));
        return 1;
    }

    std::wstring parentId = sid;
    for (const auto& seg : segs) {
        parentId = findChild(content.Get(), props.Get(), parentId, seg);
        if (parentId.empty()) {
            CloseHandle(hFile);
            writeErr("parent folder missing on device for " + toUtf8(path));
            return 1;
        }
    }
    std::wstring existing = findChild(content.Get(), props.Get(), parentId, fileName);
    if (!existing.empty()) {
        deleteObject(content.Get(), existing);
    }

    ComPtr<IPortableDeviceValues> vals;
    hr = CoCreateInstance(CLSID_PortableDeviceValues, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(&vals));
    if (FAILED(hr)) {
        CloseHandle(hFile);
        writeErr("put values failed: " + hrText(hr));
        return 1;
    }
    vals->SetStringValue(WPD_OBJECT_PARENT_ID, parentId.c_str());
    vals->SetStringValue(WPD_OBJECT_NAME, fileName.c_str());
    vals->SetStringValue(WPD_OBJECT_ORIGINAL_FILE_NAME, fileName.c_str());
    vals->SetUnsignedLargeIntegerValue(WPD_OBJECT_SIZE, (ULONGLONG)fsize.QuadPart);
    vals->SetGuidValue(WPD_OBJECT_CONTENT_TYPE, WPD_CONTENT_TYPE_GENERIC_FILE);
    vals->SetGuidValue(WPD_OBJECT_FORMAT, WPD_OBJECT_FORMAT_UNSPECIFIED);

    ComPtr<IStream> tempStream;
    DWORD optBuf = 0;
    hr = content->CreateObjectWithPropertiesAndData(vals.Get(), &tempStream, &optBuf, nullptr);
    if (FAILED(hr) || !tempStream) {
        CloseHandle(hFile);
        writeErr("create MTP file failed: " + hrText(hr));
        return 1;
    }
    DWORD bufSize = std::max<DWORD>(optBuf ? optBuf : (1u << 20), 1u << 18);
    bufSize = std::min<DWORD>(bufSize, 4u << 20);
    std::vector<BYTE> buf(bufSize);
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(hFile, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
            CloseHandle(hFile);
            writeErr("read local file failed");
            return 1;
        }
        if (got == 0) {
            break;
        }
        ULONG written = 0;
        hr = tempStream->Write(buf.data(), got, &written);
        if (FAILED(hr) || written != got) {
            CloseHandle(hFile);
            writeErr("write MTP stream failed: " + hrText(hr));
            return 1;
        }
    }
    CloseHandle(hFile);
    hr = tempStream->Commit(STGC_DEFAULT);
    if (FAILED(hr)) {
        writeErr("commit MTP file failed: " + hrText(hr));
        return 1;
    }
    return 0;
}

int cmdRm(const std::wstring& devId, const std::wstring& sid, const std::wstring& path)
{
    ComPtr<IPortableDevice> dev;
    ComPtr<IPortableDeviceContent> content;
    ComPtr<IPortableDeviceProperties> props;
    HRESULT hr = openDevice(devId, GENERIC_READ | GENERIC_WRITE, dev, content, props);
    if (FAILED(hr)) {
        writeErr("open device failed: " + hrText(hr));
        return 1;
    }
    std::wstring objId = resolvePath(content.Get(), props.Get(), sid, path);
    if (objId.empty()) {
        return 2;
    }
    hr = deleteObject(content.Get(), objId);
    if (FAILED(hr)) {
        writeErr("delete failed: " + hrText(hr));
        return 1;
    }
    return 0;
}

int cmdRename(const std::wstring& devId, const std::wstring& sid, const std::wstring& path,
              const std::wstring& newName)
{
    ComPtr<IPortableDevice> dev;
    ComPtr<IPortableDeviceContent> content;
    ComPtr<IPortableDeviceProperties> props;
    HRESULT hr = openDevice(devId, GENERIC_READ | GENERIC_WRITE, dev, content, props);
    if (FAILED(hr)) {
        writeErr("open device failed: " + hrText(hr));
        return 1;
    }
    std::wstring objId = resolvePath(content.Get(), props.Get(), sid, path);
    if (objId.empty()) {
        writeErr("not found: " + toUtf8(path));
        return 2;
    }
    auto trySet = [&](REFPROPERTYKEY key) -> bool {
        ComPtr<IPortableDeviceValues> vals;
        if (FAILED(CoCreateInstance(CLSID_PortableDeviceValues, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&vals)))) {
            return false;
        }
        vals->SetStringValue(key, newName.c_str());
        ComPtr<IPortableDeviceValues> results;
        HRESULT r = props->SetValues(objId.c_str(), vals.Get(), &results);
        if (FAILED(r)) {
            return false;
        }
        HRESULT propHr = S_OK;
        if (results && SUCCEEDED(results->GetErrorValue(key, &propHr)) && FAILED(propHr)) {
            return false;
        }
        return true;
    };
    if (!trySet(WPD_OBJECT_ORIGINAL_FILE_NAME) && !trySet(WPD_OBJECT_NAME)) {
        writeErr("rename failed for " + toUtf8(path));
        return 1;
    }
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        writeErr("usage: o2n-mtp <storages|info|list|mkdir|get|put|rm|rename> ...");
        return 2;
    }
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        writeErr("CoInitializeEx failed: " + hrText(hr));
        return 1;
    }
    int rc = 2;
    std::wstring cmd = argv[1];
    if (cmd == L"storages" && argc == 2) {
        rc = cmdStorages();
    } else if (cmd == L"info" && argc == 5) {
        rc = cmdInfo(argv[2], argv[3], argv[4]);
    } else if (cmd == L"list" && argc == 5) {
        rc = cmdList(argv[2], argv[3], argv[4]);
    } else if (cmd == L"mkdir" && argc == 5) {
        rc = cmdMkdir(argv[2], argv[3], argv[4]);
    } else if (cmd == L"get" && argc == 6) {
        rc = cmdGet(argv[2], argv[3], argv[4], argv[5]);
    } else if (cmd == L"put" && argc == 6) {
        rc = cmdPut(argv[2], argv[3], argv[4], argv[5]);
    } else if (cmd == L"rm" && argc == 5) {
        rc = cmdRm(argv[2], argv[3], argv[4]);
    } else if (cmd == L"rename" && argc == 6) {
        rc = cmdRename(argv[2], argv[3], argv[4], argv[5]);
    } else {
        writeErr("bad arguments");
        rc = 2;
    }
    CoUninitialize();
    return rc;
}
