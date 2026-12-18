#pragma once

#include <cstdint>
#include <span>
#include <tuple>
#include <vector>
#include <v8.h>

// Helpers that compile against both older V8 (13.x) and newer V8 (15.x+).
// Newer V8 requires an ExternalPointerTypeTag for External::New/Value; tag 0
// is kExternalPointerTypeTagDefault, which older headers don't define.
namespace frogjs {

template <typename E = v8::External>
inline v8::Local<v8::External> NewExternal(v8::Isolate* isolate, void* value) {
    if constexpr (requires { E::New(isolate, value, uint16_t{0}); }) {
        return E::New(isolate, value, uint16_t{0});
    } else {
        return E::New(isolate, value);
    }
}

template <typename T, typename E = v8::External>
inline T* ExternalValue(v8::Local<v8::Value> value) {
    v8::Local<E> external = value.As<E>();
    if constexpr (requires { external->Value(uint16_t{0}); }) {
        return static_cast<T*>(external->Value(uint16_t{0}));
    } else {
        return static_cast<T*>(external->Value());
    }
}

// The data a FunctionCallback was created with (Function::New's third
// argument). V8 15.9 replaced Data() with DataV2(), which returns a v8::Data;
// 15.8 has only Data(), already deprecated.
template <typename Info>
inline v8::Local<v8::Value> CallbackData(const Info& args) {
    if constexpr (requires { args.DataV2(); }) {
        return args.DataV2().template As<v8::Value>();
    } else {
        return args.Data();
    }
}

// The buffer behind a view. V8 16 removed Buffer(); 13.x doesn't have GetBuffer().
template <typename V = v8::ArrayBufferView>
inline auto ViewBuffer(v8::Local<V> view) {
    if constexpr (requires { view->GetBuffer(); }) {
        return view->GetBuffer();
    } else {
        return view->Buffer();
    }
}

// Copy a string's Latin-1 code units (each char must be <= 0xFF) into buffer,
// which must hold str->Length() bytes. V8 15 renamed WriteOneByteV2 to
// WriteOneByte; the old WriteOneByte signature in 13.x is deprecated.
template <typename S = v8::String>
inline void WriteOneByte(v8::Isolate* isolate, v8::Local<S> str, uint8_t* buffer) {
    uint32_t length = static_cast<uint32_t>(str->Length());
    if constexpr (requires { str->WriteOneByte(isolate, uint32_t{0}, length, buffer, 0); }) {
        str->WriteOneByte(isolate, 0, length, buffer, 0);
    } else {
        str->WriteOneByteV2(isolate, 0, length, buffer, 0);
    }
}

// Copy a string's UTF-16 code units into buffer, which must hold str->Length()
// units. Same rename as WriteOneByte (WriteV2 in 13.x, Write in 15.x).
template <typename S = v8::String>
inline void WriteTwoByte(v8::Isolate* isolate, v8::Local<S> str, uint16_t* buffer) {
    uint32_t length = static_cast<uint32_t>(str->Length());
    if constexpr (requires { str->Write(isolate, uint32_t{0}, length, buffer, 0); }) {
        str->Write(isolate, 0, length, buffer, 0);
    } else {
        str->WriteV2(isolate, 0, length, buffer, 0);
    }
}

// Encode a string as UTF-8 into buffer, which must hold capacity bytes (no NUL
// is added). Lone surrogates become U+FFFD. WriteUtf8V2 in 13.x, WriteUtf8 in 15.x.
template <typename S = v8::String>
inline size_t WriteUtf8(v8::Isolate* isolate, v8::Local<S> str, char* buffer, size_t capacity) {
    if constexpr (requires { str->WriteUtf8V2(isolate, buffer, capacity, S::WriteFlags::kReplaceInvalidUtf8); }) {
        return str->WriteUtf8V2(isolate, buffer, capacity, S::WriteFlags::kReplaceInvalidUtf8);
    } else {
        return str->WriteUtf8(isolate, buffer, capacity, S::WriteFlags::kReplaceInvalidUtf8);
    }
}

// Length of a string in UTF-8 bytes (Utf8LengthV2 in 13.x, Utf8Length in 15.x)
template <typename S = v8::String>
inline size_t Utf8Length(v8::Isolate* isolate, v8::Local<S> str) {
    if constexpr (requires { str->Utf8LengthV2(isolate); }) {
        return str->Utf8LengthV2(isolate);
    } else {
        return str->Utf8Length(isolate);
    }
}

// An element of a FixedArray: Get(context, i) in 13.x, Get(i) in 15.x
template <typename F = v8::FixedArray>
inline v8::Local<v8::Data> FixedArrayGet(v8::Local<v8::Context> context, v8::Local<F> array, int i) {
    if constexpr (requires { array->Get(i); }) {
        (void)context;
        return array->Get(i);
    } else {
        return array->Get(context, i);
    }
}

// A synthetic module. V8 15 takes a std::span and evaluation steps that
// return a Promise; 13.x takes a MemorySpan and steps that return a value.
using SyntheticStepsPromise = v8::MaybeLocal<v8::Promise> (*)(v8::Local<v8::Context>, v8::Local<v8::Module>);
using SyntheticStepsValue = v8::MaybeLocal<v8::Value> (*)(v8::Local<v8::Context>, v8::Local<v8::Module>);

template <typename M = v8::Module>
inline v8::Local<v8::Module> CreateSyntheticModule(v8::Isolate* isolate, v8::Local<v8::String> name,
                                                   const std::vector<v8::Local<v8::String>>& export_names,
                                                   SyntheticStepsPromise steps_promise, SyntheticStepsValue steps_value) {
    if constexpr (requires { M::CreateSyntheticModule(isolate, name, std::span<const v8::Local<v8::String>>(export_names), steps_promise); }) {
        (void)steps_value;
        return M::CreateSyntheticModule(isolate, name, std::span<const v8::Local<v8::String>>(export_names), steps_promise);
    } else {
        (void)steps_promise;
        return M::CreateSyntheticModule(isolate, name,
            v8::MemorySpan<const v8::Local<v8::String>>(export_names.data(), export_names.size()), steps_value);
    }
}

// The message of the first top-level await that can't finish. V8 15 returns a
// pair of vectors, 13.x a vector of (module, message) tuples.
template <typename M = v8::Module>
inline v8::Local<v8::Message> FirstStalledAwait(v8::Isolate* isolate, v8::Local<M> module) {
    auto stalled = module->GetStalledTopLevelAwaitMessages(isolate);
    if constexpr (requires { stalled.second; }) {
        if (stalled.second.empty()) return {};
        return stalled.second[0];
    } else {
        if (stalled.empty()) return {};
        return std::get<1>(stalled[0]);
    }
}

}  // namespace frogjs
