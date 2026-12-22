// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
static HANDLE output;
static void note(const char* label, void *p) {
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(p, &mbi, sizeof mbi);
    char path[MAX_PATH]{};
    if(mbi.AllocationBase) GetModuleFileNameA((HMODULE)mbi.AllocationBase,path,MAX_PATH);
    char msg[500]; auto slash=strrchr(path,'\\');
    auto size=snprintf(msg,sizeof msg,"%s %s+%llx\n",label,slash?slash+1:"unknown",mbi.AllocationBase?(unsigned long long)p-(unsigned long long)mbi.AllocationBase:0ull);
    DWORD w;
    WriteFile(output,msg,size,&w,nullptr);
}
static LONG CALLBACK report(EXCEPTION_POINTERS* x) {
    if(x->ExceptionRecord->ExceptionCode==EXCEPTION_ACCESS_VIOLATION) {
        static LONG busy;
        if(InterlockedIncrement(&busy)==1) {
            note("AV",x->ExceptionRecord->ExceptionAddress);
            void* a[64];
            auto n=CaptureStackBackTrace(0,64,a,nullptr);
            for(unsigned i=0;i<n;i++) note("frame",a[i]);
            FlushFileBuffers(output);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
using Init=void(*)(void*,int);
struct InitTable { int level; void* context; Init init; Init uninit; };
static void initialize(void*,int) {}
static void uninitialize(void*,int) {note("unload",(void*)&uninitialize);}
extern "C" __declspec(dllexport) unsigned char trace_initialization(void*,void*,InitTable* table) {
    HMODULE module{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN|GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,(LPCWSTR)&output,&module);
    output=CreateFileW(L"offsets.txt",GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    note("loaded",(void*)&initialize);
    AddVectoredExceptionHandler(1,report);
    *table={2,nullptr,initialize,uninitialize};
    return 1;
}
