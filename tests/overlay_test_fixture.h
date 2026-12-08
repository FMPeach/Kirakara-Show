#pragma once

#include "kirakara/show/project_parser.hpp"
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <regex>
#include <stdexcept>

inline std::wstring layer_test_env(const wchar_t* name) {
    const auto size=GetEnvironmentVariableW(name,nullptr,0);
    if(!size) return {};
    std::wstring value(size,L'\0');
    value.resize(GetEnvironmentVariableW(name,value.data(),size));
    return value;
}

inline kirakara::show::ProjectParseResult layer_test_project() {
    const auto path=layer_test_env(L"KIRAKARA_LAYER_TEST_KRL");
    std::ifstream input(std::filesystem::path(path),std::ios::binary);
    if(!input) throw std::runtime_error("external fixture is not readable");
    const std::string text(std::istreambuf_iterator<char>(input),{});
    auto result=kirakara::show::parse_project_text(text);
    if(!result.config_valid && !layer_test_env(L"KIRAKARA_LAYER_NORMALIZE_FIXTURE").empty()) {
        result=kirakara::show::parse_project_text(std::regex_replace(text,
            std::regex(",([\\r\\n\\t ]*[}\\]])"),"$1"));
        std::cout<<"test-only trailing-comma normalization applied\n";
    }
    if(!result.config_valid || result.document.lines.empty()) throw std::runtime_error("invalid external fixture");
    return result;
}

// Diagnostics only: choose a real adapter without changing Show negotiation.
// A missing requested adapter is a test failure, never an implicit WARP result.
inline Microsoft::WRL::ComPtr<ID3D11Device> layer_test_device() {
    using Microsoft::WRL::ComPtr;
    auto name=layer_test_env(L"KIRAKARA_LAYER_TEST_GPU");
    if(name.empty()) return {};
    ComPtr<IDXGIFactory1> factory;
    if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) throw std::runtime_error("DXGI factory");
    for(UINT i=0;;++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if(FAILED(factory->EnumAdapters1(i,&adapter))) break;
        DXGI_ADAPTER_DESC1 description{};adapter->GetDesc1(&description);
        if(std::wstring(description.Description).find(name)==std::wstring::npos) continue;
        ComPtr<ID3D11Device> device;
        const auto result=D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_VIDEO_SUPPORT,nullptr,0,D3D11_SDK_VERSION,
            &device,nullptr,nullptr);
        if(FAILED(result)) throw std::runtime_error("requested adapter device creation failed");
        std::wcout<<L"adapter="<<description.Description<<L'\n';
        return device;
    }
    throw std::runtime_error("requested test adapter was not found");
}
