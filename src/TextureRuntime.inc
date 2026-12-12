constexpr uintptr_t TextureRequest = 0x457FC0;
constexpr uintptr_t TextureClassifier = 0x454F40;
constexpr uintptr_t CreateTextureDescriptor = 0x596CC0;
constexpr uintptr_t IsTextureReusable = 0x5963C0;
using TextureReuseCheck = int (__cdecl*)(const uint32_t*);
TextureReuseCheck originalTextureReuseCheck = nullptr;
constexpr uintptr_t TextureParser = 0x5B1BA0;
constexpr uintptr_t PrepareTextureMips = 0x5B3210;
using TextureMipPreparation = int (__thiscall*)(void*, const char*, uint32_t, void***, uint32_t, uint32_t);
TextureMipPreparation originalPrepareTextureMips = nullptr;
constexpr uintptr_t TextureCallback = 0x4563B0;
constexpr uintptr_t TextureMetadataCallback = 0x456430;
constexpr uintptr_t TextureRead = 0x654E00;
constexpr uintptr_t TextureWorkerReadReturn = 0x4583B3;
constexpr uintptr_t ForcedTextureBuffer = 0xB130A4;
constexpr uint32_t ForcedTextureBufferUpperBound = 0xB930A4 - ForcedTextureBuffer;
// 2048x2048 BGRA8 with its full mip chain and BLP2 header needs about 22 MiB.
constexpr uint32_t LargeTextureBufferLimit = 24 * 1024 * 1024;
constexpr uintptr_t QueueTextureWork = 0x458600;
constexpr uintptr_t ReleaseTextureWork = 0x458560;
constexpr uintptr_t AppendTextureWork = 0x458E40;
constexpr uintptr_t PendingTextureList = 0xB930A4;
constexpr uint32_t TextureQueueBudget = 0x200000;
constexpr uintptr_t PendingTextureAdmission = 0x455202;
constexpr uintptr_t PendingTextureQueueReturn = 0x45527A;
constexpr uintptr_t TextureQueueUsedBytes = 0xBE13B0;
void* originalPendingTextureAdmission = nullptr;
using AppendTextureWorkOperation = void (__thiscall*)(void*, void*);
AppendTextureWorkOperation originalAppendTextureWork = nullptr;
constexpr uintptr_t ForcedTextureQueueReturn = 0x454C01;
using TextureWorkOperation = void (__cdecl*)(void*);
TextureWorkOperation originalQueueTextureWork = nullptr;
TextureWorkOperation originalReleaseTextureWork = nullptr;
void* volatile largeTextureBuffer = nullptr;
volatile LONG textureHooksReady = 0;
using ReadTexture = int (__stdcall*)(HANDLE, void*, uint32_t, uintptr_t, uintptr_t, uintptr_t);
ReadTexture originalTextureRead = nullptr;
using CompleteTexture = void (__cdecl*)(void*);
CompleteTexture originalTextureCallback = nullptr;
CompleteTexture originalTextureMetadataCallback = nullptr;
using ParseTexture = int (__thiscall*)(void*, const void*);
ParseTexture originalTextureParser = nullptr;
using RequestTexture = void* (__cdecl*)(const char*, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
using ClassifyTexture = void* (__cdecl*)(uint32_t, uint32_t, uint32_t, uint32_t, void*, uintptr_t, uint32_t);
RequestTexture originalTextureRequest = nullptr;
ClassifyTexture originalTextureClassifier = nullptr;
volatile LONG textureRemaining = 0;
thread_local bool inTextureProbeCallback = false;
thread_local void* rawBgraProbeResource = nullptr;
thread_local const void* rawBgraProbeSource = nullptr;
thread_local bool rawBgraProbeParsed = false;
thread_local bool rawBgraMipsVerified = false;
thread_local void* oversizedProbeResource = nullptr;

bool DetachBorrowedTextureMips(void* resource)
{
    __try {
        auto** mipTable = reinterpret_cast<void**>(static_cast<char*>(resource) + 0x120);
        auto* sharedTable = *reinterpret_cast<void* const*>(0x00BE13AC);
        if (!sharedTable || *mipTable != sharedTable)
            return false;
        *mipTable = nullptr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool SetProbeTextureSelectors(void* resource, uint32_t width, uint32_t height,
    uint32_t expectedFormat, uint32_t expectedRawFormat, uint32_t format, uint32_t rawFormat)
{
    __try {
        auto* fields = static_cast<uint32_t*>(resource);
        if (fields[0x144 / 4] != width || fields[0x148 / 4] != height ||
            fields[0x14c / 4] != expectedFormat || fields[0x118 / 4] != expectedRawFormat ||
            !fields[0x120 / 4])
            return false;
        fields[0x118 / 4] = rawFormat;
        fields[0x14c / 4] = format;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool IsTextureProbePath(const char* path) {
    if(!path)return false;const auto n=std::strlen(path);
    return n>=4 && !_stricmp(path+n-4,".blp");
}

void* __cdecl ObserveTextureRequest(const char* name, uintptr_t a2, uintptr_t a3,
    uintptr_t a4, uintptr_t a5, uintptr_t a6)
{
    const DWORD incomingError = GetLastError();
    char path[260];
    if (InterlockedCompareExchange(&textureRemaining, 0, 0) <= 0 ||
        !CopyAssetPath(name, path, false) || !IsTextureProbePath(path)) {
        SetLastError(incomingError);
        return originalTextureRequest(name, a2, a3, a4, a5, a6);
    }
    const LONG id = InterlockedIncrement(&serial);
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    Record("BLP_REQUEST", id, path, -1, caller);
    char arguments[132];
    std::snprintf(arguments, sizeof(arguments), "a2=%08X a3=%08X a4=%08X a5=%08X a6=%08X",
        static_cast<unsigned>(a2), static_cast<unsigned>(a3), static_cast<unsigned>(a4),
        static_cast<unsigned>(a5), static_cast<unsigned>(a6));
    Record("BLP_REQUEST_ARGS", id, arguments, -1, caller);
    SetLastError(incomingError);
    auto result = originalTextureRequest(name, a2, a3, a4, a5, a6);
    const DWORD outgoingError = GetLastError();
    Record("BLP_REQUEST_RETURN", id, path, result ? 1 : 0, caller);
    SetLastError(outgoingError);
    return result;
}

void* __cdecl ObserveTextureClassifier(uint32_t width, uint32_t height, uint32_t selector,
    uint32_t flags, void* resource, uintptr_t callback, uint32_t rawSelector)
{
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const bool compatibleResource = caller == 0x45615F && resource &&
        (resource == oversizedProbeResource || resource == rawBgraProbeResource);
    const LONG budget = InterlockedCompareExchange(&textureRemaining, 0, 0);
    const bool trace = (inTextureProbeCallback || width >= 1024 || height >= 1024 ||
        (width == 256 && height == 128)) && budget > 0 &&
        InterlockedCompareExchange(&textureRemaining, budget - 1, budget) == budget;
    if (!trace && !compatibleResource)
        return originalTextureClassifier(width, height, selector, flags, resource, callback, rawSelector);
    const DWORD incomingError = GetLastError();
    char context[120];
    std::snprintf(context, sizeof(context), "%ux%u selectors=%u/%u resource=%p",
        width, height, selector, rawSelector, resource);
    const LONG id = trace ? InterlockedIncrement(&serial) : 0;
    if (trace) Record("BLP_CLASSIFY", id, context, -1, caller);
    const bool corrected = rawBgraMipsVerified && resource && resource == rawBgraProbeResource &&
        caller == 0x45615F && RebornBLP::RawSelectors(selector,rawSelector) &&
        SetProbeTextureSelectors(resource,width,height,selector,rawSelector,1,2);
    if (trace && corrected) Record("BLP_BGRA_FORMAT", id, "forwarding uncompressed selectors 1/2", -1, caller);
    const bool nativeDxt = (selector == 5 && rawSelector == 0) ||
        (selector == 6 && rawSelector == 1) || (selector == 7 && rawSelector == 7);
    SetLastError(incomingError);
    void* result = nullptr;
    if (resource == oversizedProbeResource && resource && caller == 0x45615F &&
        (width >= 1024 || height >= 1024) &&
        (resource == rawBgraProbeResource ? corrected : nativeDxt)) {
        // Reproduce the classifier's fresh descriptor path for validated large BLPs.
        // Recycle eligibility is checked separately to retain stock upload flags.
        using CreateDescriptor = void (__cdecl*)(const uint32_t*, void**);
        const auto* selectorClasses = reinterpret_cast<const uint32_t*>(0x912E3C);
        const uint32_t descriptor[] = {0, width, height, 0, corrected ? 1u : selector,
            selectorClasses[corrected ? 2 : rawSelector],
            flags & ~0x40u, reinterpret_cast<uintptr_t>(resource), callback};
        reinterpret_cast<CreateDescriptor>(CreateTextureDescriptor)(descriptor, &result);
        if (trace) Record("BLP_LARGE_DESCRIPTOR", id, context, result ? 1 : 0, caller);
    } else {
        result = originalTextureClassifier(width, height, corrected ? 1 : selector, flags,
            resource, callback, corrected ? 2 : rawSelector);
    }
    const DWORD outgoingError = GetLastError();
    if (corrected && !result)
        SetProbeTextureSelectors(resource,width,height,1,2,selector,rawSelector);
    if (!result && compatibleResource && (nativeDxt || corrected) &&
        DetachBorrowedTextureMips(resource) && trace)
        Record("BLP_BORROW_DETACHED", id, "shared mip table retained by client", -1, caller);
    if (trace) Record("BLP_CLASSIFY_RETURN", id, context, result ? 1 : 0, caller);
    SetLastError(outgoingError);
    return result;
}

bool ReadTextureProbeHeader(const void* source, uint32_t (&header)[5])
{
    if (!source) return false;
    __try {
        std::memcpy(header, source, sizeof(header));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return header[0] == 0x32504c42 && header[1] == 1 &&
        (inTextureProbeCallback || (header[3] == 2048 && header[4] == 1024) ||
         (header[3] == 256 && header[4] == 128));
}

bool ValidateLargeTextureMips(const uint8_t* header, uint32_t size, uint32_t width,
    uint32_t height, uint32_t compressedBlockBytes)
{
    uint32_t offset = 1172;
    bool complete = false;
    for (unsigned mip = 0; mip < 16; ++mip) {
        const uint32_t actualOffset = NativeBGRACompatibility::U32(header + 20 + mip * 4);
        const uint32_t actualBytes = NativeBGRACompatibility::U32(header + 84 + mip * 4);
        if (complete) {
            if (actualOffset || actualBytes) return false;
            continue;
        }
        const uint32_t bytes = compressedBlockBytes
            ? ((width + 3) / 4) * ((height + 3) / 4) * compressedBlockBytes
            : width * height * 4;
        if (actualOffset != offset || actualBytes != bytes || offset > size || bytes > size - offset)
            return false;
        offset += bytes;
        complete = width == 1 && height == 1;
        width = (std::max)(1u, width / 2);
        height = (std::max)(1u, height / 2);
    }
    return complete && offset == size;
}

int __fastcall ObserveTextureParser(void* object, void*, const void* source)
{
    const DWORD incomingError = GetLastError();
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const bool rawBgra = caller == 0x455F68 && rawBgraProbeSource && source == rawBgraProbeSource;
    const LONG budget = InterlockedCompareExchange(&textureRemaining, 0, 0);
    uint32_t header[5];
    if (budget <= 0 || !ReadTextureProbeHeader(source, header) ||
        InterlockedCompareExchange(&textureRemaining, budget - 1, budget) != budget) {
        SetLastError(incomingError);
        const int result = originalTextureParser(object, source);
        if (rawBgra) rawBgraProbeParsed = result != 0;
        return result;
    }
    char context[120];
    std::snprintf(context, sizeof(context), "%ux%u encoding=%u alpha=%u/%u source=%p",
        header[3], header[4], header[2] & 0xff, (header[2] >> 8) & 0xff,
        (header[2] >> 16) & 0xff, source);
    const LONG id = InterlockedIncrement(&serial);
    Record("BLP_PARSE", id, context, -1, caller);
    SetLastError(incomingError);
    const int result = originalTextureParser(object, source);
    const DWORD outgoingError = GetLastError();
    if (rawBgra)
        rawBgraProbeParsed = result != 0;
    Record("BLP_PARSE_RETURN", id, context, result, caller);
    SetLastError(outgoingError);
    return result;
}

void RejectOversizedSharedTextureBuffer(void* resource)
{
    // The worker marks even a rejected request ready. Give the parser a private
    // invalid header so it cannot mistake the shared buffer's old bytes for this file.
    static uint32_t rejectedHeader[1172 / sizeof(uint32_t)]{};
    if (resource) {
        auto* work = *reinterpret_cast<uint32_t**>(static_cast<char*>(resource) + 0x138);
        if (work && work[1] == ForcedTextureBuffer && work[2] > ForcedTextureBufferUpperBound)
            work[1] = reinterpret_cast<uintptr_t>(rejectedHeader);
    }
}

void __cdecl CompleteTextureMetadata(void* resource)
{
    const DWORD incomingError = GetLastError();
    const LONG budget = InterlockedCompareExchange(&textureRemaining, 0, 0);
    char path[260];
    if (resource && budget > 0 &&
        CopyAssetPath(static_cast<const char*>(resource) + 0x0c, path, false) &&
        IsTextureProbePath(path) &&
        InterlockedCompareExchange(&textureRemaining, budget - 1, budget) == budget) {
        Record("BLP_METADATA_CALLBACK", InterlockedIncrement(&serial), path, -1,
               reinterpret_cast<uintptr_t>(_ReturnAddress()));
    }
    SetLastError(incomingError);
    RejectOversizedSharedTextureBuffer(resource);
    originalTextureMetadataCallback(resource);
}

void __cdecl ObserveTextureCallback(void* resource)
{
    const DWORD incomingError = GetLastError();
    RejectOversizedSharedTextureBuffer(resource);
    const LONG budget = InterlockedCompareExchange(&textureRemaining, 0, 0);
    char path[260];
    if (!resource) {
        SetLastError(incomingError);
        originalTextureCallback(resource);
        return;
    }
    const bool trace = budget > 0 &&
        CopyAssetPath(static_cast<const char*>(resource) + 0x0c, path, false) &&
        IsTextureProbePath(path) &&
        InterlockedCompareExchange(&textureRemaining, budget - 1, budget) == budget;
    const LONG id = trace ? InterlockedIncrement(&serial) : 0;
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (trace) Record("BLP_CALLBACK", id, path, -1, caller);
    // Build 8606 passes *(resource->work + 4) directly to the BLP parser.
    uintptr_t work = 0, source = 0;
    uint32_t header[5]{};
    SIZE_T read = 0;
    const HANDLE process = GetCurrentProcess();
    const bool readable =
        ReadProcessMemory(process, static_cast<const char*>(resource) + 0x138,
            &work, sizeof(work), &read) && read == sizeof(work) && work &&
        ReadProcessMemory(process, reinterpret_cast<const void*>(work + 4),
            &source, sizeof(source), &read) && read == sizeof(source) && source &&
        ReadProcessMemory(process, reinterpret_cast<const void*>(source),
            header, sizeof(header), &read) && read == sizeof(header);
    if (trace) {
        char input[340];
        std::snprintf(input, sizeof(input), "magic=%08X type=%u flags=%08X dimensions=%ux%u %s",
            header[0], header[1], header[2], header[3], header[4], path);
        Record("BLP_CALLBACK_SOURCE", id, input, readable ? 1 : 0, caller);
    }
    const bool wasInProbeCallback = inTextureProbeCallback;
    void* previousRawResource = rawBgraProbeResource;
    const void* previousRawSource = rawBgraProbeSource;
    const bool previousRawParsed = rawBgraProbeParsed;
    const bool previousMipsVerified = rawBgraMipsVerified;
    void* previousOversizedResource = oversizedProbeResource;
    oversizedProbeResource = nullptr;
    rawBgraProbeResource = nullptr;
    rawBgraProbeSource = nullptr;
    rawBgraProbeParsed = false;
    rawBgraMipsVerified = false;
    const bool supportedDimensions = NativeBGRACompatibility::IsPowerOfTwo(header[3]) &&
        NativeBGRACompatibility::IsPowerOfTwo(header[4]) &&
        header[3] <= 2048 && header[4] <= 2048;
    const bool largeDimensions = supportedDimensions && (std::max)(header[3], header[4]) >= 1024;
    uint32_t compressedBlockBytes = 0;
    if (largeDimensions) {
        switch (header[2]) {
        case 0x01000002: compressedBlockBytes = 8; break;
        case 0x01010802:
        case 0x01070802: compressedBlockBytes = 16; break;
        }
    }
    // Compatibility is global: path filters above govern diagnostics only.
    // Accept both a single lossless base image and a bounded mip chain. The
    // previous exact 0x01000803 test excluded valid no-mipmap UI assets.
    const bool rawBgraHeader = RebornBLP::RawFlags(header[2]);
    if (readable && supportedDimensions && header[0] == 0x32504c42 && header[1] == 1 &&
        (rawBgraHeader || compressedBlockBytes)) {
        uint32_t size = 0;
        uint8_t mipHeader[NativeBGRACompatibility::kBLP2HeaderBytes];
        if (ReadProcessMemory(process, reinterpret_cast<const void*>(work + 8), &size, sizeof(size), &read) &&
            read == sizeof(size) && size >= 1172 && size <= LargeTextureBufferLimit &&
            ReadProcessMemory(process, reinterpret_cast<const void*>(source),
                mipHeader, sizeof(mipHeader), &read) && read == sizeof(mipHeader)) {
            if (rawBgraHeader) {
                const auto format = RebornBLP::ValidateRaw(
                    mipHeader, sizeof(mipHeader), [size](uint32_t offset, uint32_t length) {
                        return offset >= 1172 && offset <= size && length <= size - offset;
                    });
                if (format.candidate) {
                    rawBgraProbeResource = resource;
                    rawBgraProbeSource = reinterpret_cast<const void*>(source);
                    if (largeDimensions) oversizedProbeResource = resource;
                }
            } else if (ValidateLargeTextureMips(mipHeader, size, header[3], header[4], compressedBlockBytes)) {
                oversizedProbeResource = resource;
            }
        }
    }
    inTextureProbeCallback = trace || wasInProbeCallback;
    SetLastError(incomingError);
    originalTextureCallback(resource);
    const DWORD outgoingError = GetLastError();
    inTextureProbeCallback = wasInProbeCallback;
    rawBgraProbeResource = previousRawResource;
    rawBgraProbeSource = previousRawSource;
    rawBgraProbeParsed = previousRawParsed;
    rawBgraMipsVerified = previousMipsVerified;
    oversizedProbeResource = previousOversizedResource;
    if (trace) Record("BLP_CALLBACK_RETURN", id, path, -1, caller);
    SetLastError(outgoingError);
}

void __fastcall ObservePendingTextureWork(void* list, void*, void* work)
{
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (reinterpret_cast<uintptr_t>(list) == PendingTextureList && work &&
        (caller == 0x456FF9 || caller == 0x457186) &&
        InterlockedCompareExchange(&textureRemaining, 0, 0) > 0) {
        const DWORD incomingError = GetLastError();
        const auto* fields = static_cast<const uint32_t*>(work);
        char path[260];
        if (fields[3] && CopyAssetPath(reinterpret_cast<const char*>(fields[3] + 0x0C), path, false) &&
            IsTextureProbePath(path)) {
            char details[340];
            std::snprintf(details, sizeof(details), "bytes=%u budget=%u exceedsBudget=%u %s",
                fields[2], TextureQueueBudget, fields[2] > TextureQueueBudget ? 1u : 0u, path);
            Record("BLP_PENDING_WORK", InterlockedIncrement(&serial), details, -1, caller);
        }
        SetLastError(incomingError);
    }
    originalAppendTextureWork(list, work);
}

void* ReserveLargeTextureBuffer(uint32_t bytes)
{
    void* buffer = VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (buffer && InterlockedCompareExchangePointer(&largeTextureBuffer, buffer, nullptr)) {
        VirtualFree(buffer, 0, MEM_RELEASE);
        return nullptr;
    }
    return buffer;
}

uint32_t __cdecl AdmitLargePendingTexture(const uint32_t* work)
{
    const uint32_t bytes = work[2];
    if (bytes <= TextureQueueBudget || bytes > LargeTextureBufferLimit ||
        !InterlockedCompareExchange(&textureHooksReady, 0, 0))
        return 0;
    return ReserveLargeTextureBuffer(bytes) ? bytes : 0;
}

// EBX is the remaining batch budget. Admit a large job only before any
// stock work has been queued in this batch, with a buffer already reserved.
__declspec(naked) void ExpandPendingTextureAdmission()
{
    __asm {
        cmp ebx, 200000h
        jne resume
        cmp dword ptr [eax + 8], ebx
        jbe resume
        pushad
        push eax
        call AdmitLargePendingTexture
        add esp, 4
        test eax, eax
        jz restore
        mov [esp + 16], eax
    restore:
        popad
    resume:
        jmp dword ptr [originalPendingTextureAdmission]
    }
}

void __cdecl QueueTextureWithLargeBuffer(void* work)
{
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (work &&
        InterlockedCompareExchange(&textureHooksReady, 0, 0)) {
        auto* fields = static_cast<uint32_t*>(work);
        const uint32_t bytes = fields[2];
        if (caller == PendingTextureQueueReturn && bytes > TextureQueueBudget) {
            fields[1] = reinterpret_cast<uintptr_t>(
                InterlockedCompareExchangePointer(&largeTextureBuffer, nullptr, nullptr));
            // Keep the native arena fully occupied until this batch completes.
            // Its immediate admission paths subtract this value from 2 MiB.
            *reinterpret_cast<uint32_t*>(TextureQueueUsedBytes) = TextureQueueBudget;
        } else if (caller == ForcedTextureQueueReturn && fields[1] == ForcedTextureBuffer &&
            bytes > ForcedTextureBufferUpperBound &&
            bytes <= LargeTextureBufferLimit) {
            if (void* buffer = ReserveLargeTextureBuffer(bytes))
                fields[1] = reinterpret_cast<uintptr_t>(buffer);
        }
    }
    originalQueueTextureWork(work);
}

void __cdecl ReleaseTextureWithLargeBuffer(void* work)
{
    // The original waits for the worker and may recycle the work record itself.
    void* buffer = reinterpret_cast<void*>(static_cast<uint32_t*>(work)[1]);
    originalReleaseTextureWork(work);
    if (buffer && InterlockedCompareExchangePointer(&largeTextureBuffer, nullptr, buffer) == buffer)
        VirtualFree(buffer, 0, MEM_RELEASE);
}

int __stdcall ObserveTextureRead(HANDLE file, void* destination, uint32_t bytes,
    uintptr_t a4, uintptr_t a5, uintptr_t a6)
{
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    // A forced read cannot extend beyond the next independently used queue globals.
    // The bound is deliberately an upper bound, not a claim about usable capacity.
    if (caller == TextureWorkerReadReturn &&
        reinterpret_cast<uintptr_t>(destination) == ForcedTextureBuffer &&
        bytes > ForcedTextureBufferUpperBound && !a4 && !a5 && !a6) {
        if (InterlockedCompareExchange(&textureRemaining, 0, 0) > 0) {
            char context[120];
            std::snprintf(context, sizeof(context), "bytes=%u fixedBufferUpperBound=%u",
                bytes, ForcedTextureBufferUpperBound);
            Record("BLP_READ_OVERSIZE", InterlockedIncrement(&serial), context, 0, caller);
        }
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    const bool privateBuffer = caller == TextureWorkerReadReturn && destination &&
        InterlockedCompareExchangePointer(&largeTextureBuffer, nullptr, nullptr) == destination;
    const bool trace = caller == TextureWorkerReadReturn && (privateBuffer || bytes > TextureQueueBudget) &&
        InterlockedCompareExchange(&textureRemaining, 0, 0) > 0;
    if (!trace && !privateBuffer)
        return originalTextureRead(file, destination, bytes, a4, a5, a6);
    const DWORD incomingError = GetLastError();
    const LONG id = trace ? InterlockedIncrement(&serial) : 0;
    char context[240];
    uint32_t fileKind = UINT32_MAX;
    SIZE_T kindBytes = 0;
    if (trace && file)
        ReadProcessMemory(GetCurrentProcess(), file, &fileKind, sizeof(fileKind), &kindBytes);
    std::snprintf(context, sizeof(context), "file=%p destination=%p bytes=%u handleKind=%u private=%u",
        file, destination, bytes, fileKind, privateBuffer ? 1u : 0u);
    if (trace) Record("BLP_EXTERNAL_READ", id, context, -1, caller);
    SetLastError(incomingError);
    // The stock worker passes NULL for its optional output byte count.
    uint32_t transferred = 0;
    const auto countOutput = a4 ? a4 : reinterpret_cast<uintptr_t>(&transferred);
    const int result = originalTextureRead(file, destination, bytes, countOutput, a5, a6);
    const DWORD outgoingError = GetLastError();
    if (privateBuffer && (!result || (!a4 && transferred != bytes)))
        *static_cast<uint32_t*>(destination) = 0;
    if (!trace)
        return result;
    MEMORY_BASIC_INFORMATION region{};
    size_t regionRemaining = 0;
    if (VirtualQuery(destination, &region, sizeof(region)) == sizeof(region)) {
        const auto offset = reinterpret_cast<uintptr_t>(destination) -
            reinterpret_cast<uintptr_t>(region.BaseAddress);
        if (offset < region.RegionSize) regionRemaining = region.RegionSize - offset;
    }
    std::snprintf(context, sizeof(context),
        "file=%p destination=%p bytes=%u transferred=%u winError=%lu regionRemaining=%zu protection=%08lX",
        file, destination, bytes, transferred, outgoingError, regionRemaining, region.Protect);
    Record("BLP_EXTERNAL_READ_RETURN", id, context, result, caller);
    SetLastError(outgoingError);
    return result;
}

int __cdecl CheckTextureReuse(const uint32_t* descriptor)
{
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == 0x455451 && descriptor &&
        (descriptor[0x14 / 4] >= 1024 || descriptor[0x18 / 4] >= 1024))
        return 0;
    return originalTextureReuseCheck(descriptor);
}

int __fastcall ObserveTextureMipPreparation(void* parser, void*, const char* path,
    uint32_t selector, void*** mipTable, uint32_t mipBias, uint32_t borrow)
{
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const int result = originalPrepareTextureMips(parser, path, selector, mipTable, mipBias, borrow);
    if (caller == 0x456079 && (oversizedProbeResource || rawBgraProbeParsed || inTextureProbeCallback)) {
        const DWORD error = GetLastError();
        void* mipZero = result && mipTable && *mipTable ? **mipTable : nullptr;
        const uint8_t* expected = nullptr;
        unsigned checkedMips = 0;
        unsigned declaredMips = 0;
        if (rawBgraProbeParsed && rawBgraProbeSource) {
            const auto* source = static_cast<const uint8_t*>(rawBgraProbeSource);
            expected = source + NativeBGRACompatibility::U32(source + 20);
            const auto* prepared = result && mipTable ? *mipTable : nullptr;
            for (unsigned level = 0; level < NativeBGRACompatibility::kMaxMips; ++level) {
                const auto offset = NativeBGRACompatibility::U32(source + 20 + level * 4);
                if (!offset) break;
                ++declaredMips;
                if (prepared && borrow == 1 && mipBias == 0 && prepared[level] == source + offset)
                    ++checkedMips;
            }
            rawBgraMipsVerified = declaredMips != 0 && checkedMips == declaredMips;
        }
        char details[512];
        std::snprintf(details, sizeof(details),
            "selector=%u bias=%u borrow=%u mip0=%p expectedRawMip0=%p rawMips=%u/%u path=%s",
            selector, mipBias, borrow, mipZero, expected, checkedMips, declaredMips,path?path:"<null>");
        Record("BLP_MIPS_PREPARED", InterlockedIncrement(&serial), details, result != 0, caller);
        // This failure skips both the classifier and the normal shared-table clear.
        void* resource = oversizedProbeResource ? oversizedProbeResource : rawBgraProbeResource;
        if (!result && resource && borrow == 1 &&
            static_cast<void*>(mipTable) == static_cast<char*>(resource) + 0x120 &&
            DetachBorrowedTextureMips(resource))
            Record("BLP_MIPS_BORROW_DETACHED", InterlockedIncrement(&serial), details, 1, caller);
        SetLastError(error);
    }
    return result;
}

const char* InstallTextureCompatibility()
{
    if (!IsExpected8606Image() ||
        !NativeLuaTools::Match(TextureRequest, "\x55\x8b\xec\x81\xec\x18\x01\x00\x00", 9) ||
        !NativeLuaTools::Match(TextureClassifier, "\x55\x8b\xec\x83\xec\x4c\x56\x57", 8) ||
        !NativeLuaTools::Match(TextureParser, "\x55\x8b\xec\x53\x56\x57\x8b\xd9", 8) ||
        !NativeLuaTools::Match(TextureCallback, "\x55\x8b\xec\x56\x8b\x75\x08\x8b\x86\x38\x01\x00\x00", 13) ||
        !NativeLuaTools::Match(TextureMetadataCallback,
            "\x55\x8b\xec\x56\x8b\x75\x08\x8b\x86\x38\x01\x00\x00\x8b\x50\x04\x8b\xce\xe8\xa9\xfd\xff\xff", 23) ||
        !NativeLuaTools::Match(TextureRead, "\x55\x33\xed\x39\x6c\x24\x18", 7) ||
        !NativeLuaTools::Match(0x4583AE, "\xe8\x4d\xca\x1f\x00\x85\xc0", 7) ||
        !NativeLuaTools::Match(QueueTextureWork, "\x55\x8b\xec\xb9\xa8\x18\xbe\x00", 8) ||
        !NativeLuaTools::Match(ReleaseTextureWork, "\x55\x8b\xec\x56\x57\xb9\xa8\x18\xbe\x00", 10) ||
        !NativeLuaTools::Match(AppendTextureWork, "\x55\x8b\xec\x56\x57\x8b\x7d\x08", 8) ||
        !NativeLuaTools::Match(0x456FF4, "\xe8\x47\x1e\x00\x00", 5) ||
        !NativeLuaTools::Match(0x457181, "\xe8\xba\x1c\x00\x00", 5) ||
        !NativeLuaTools::Match(0x454BFC, "\xe8\xff\x39\x00\x00", 5) ||
        !NativeLuaTools::Match(PendingTextureAdmission, "\x3b\x58\x08\x8b\x0d\xa4\x30\xb9\x00", 9) ||
        !NativeLuaTools::Match(0x455273, "\x2b\xd9\xe8\x86\x33\x00\x00", 7) ||
        !NativeLuaTools::Match(CreateTextureDescriptor, "\x55\x8b\xec\x8b\x45\x0c", 6) ||
        !NativeLuaTools::Match(IsTextureReusable, "\x55\x8b\xec\x8b\x45\x08\x85\xc0", 8) ||
        !NativeLuaTools::Match(0x45544C, "\xe8\x6f\x0f\x14\x00\x83\xc4\x0c", 8) ||
        !NativeLuaTools::Match(PrepareTextureMips, "\x55\x8b\xec\x56\x8b\x75\x14", 7) ||
        !NativeLuaTools::Match(0x456074, "\xe8\x97\xd1\x15\x00\x85\xc0", 7))
        return "BLP_SIGNATURE_MISMATCH";
    const struct Hook {
        void* target;
        void* detour;
        void** original;
    } hooks[] = {
        {reinterpret_cast<void*>(TextureRequest), reinterpret_cast<void*>(&ObserveTextureRequest),
            reinterpret_cast<void**>(&originalTextureRequest)},
        {reinterpret_cast<void*>(TextureClassifier), reinterpret_cast<void*>(&ObserveTextureClassifier),
            reinterpret_cast<void**>(&originalTextureClassifier)},
        {reinterpret_cast<void*>(TextureParser), reinterpret_cast<void*>(&ObserveTextureParser),
            reinterpret_cast<void**>(&originalTextureParser)},
        {reinterpret_cast<void*>(TextureCallback), reinterpret_cast<void*>(&ObserveTextureCallback),
            reinterpret_cast<void**>(&originalTextureCallback)},
        {reinterpret_cast<void*>(TextureMetadataCallback), reinterpret_cast<void*>(&CompleteTextureMetadata),
            reinterpret_cast<void**>(&originalTextureMetadataCallback)},
        {reinterpret_cast<void*>(TextureRead), reinterpret_cast<void*>(&ObserveTextureRead),
            reinterpret_cast<void**>(&originalTextureRead)},
        {reinterpret_cast<void*>(IsTextureReusable), reinterpret_cast<void*>(&CheckTextureReuse),
            reinterpret_cast<void**>(&originalTextureReuseCheck)},
        {reinterpret_cast<void*>(PrepareTextureMips), reinterpret_cast<void*>(&ObserveTextureMipPreparation),
            reinterpret_cast<void**>(&originalPrepareTextureMips)},
        {reinterpret_cast<void*>(ReleaseTextureWork), reinterpret_cast<void*>(&ReleaseTextureWithLargeBuffer),
            reinterpret_cast<void**>(&originalReleaseTextureWork)},
        {reinterpret_cast<void*>(QueueTextureWork), reinterpret_cast<void*>(&QueueTextureWithLargeBuffer),
            reinterpret_cast<void**>(&originalQueueTextureWork)},
        {reinterpret_cast<void*>(AppendTextureWork), reinterpret_cast<void*>(&ObservePendingTextureWork),
            reinterpret_cast<void**>(&originalAppendTextureWork)},
        {reinterpret_cast<void*>(PendingTextureAdmission), reinterpret_cast<void*>(&ExpandPendingTextureAdmission),
            &originalPendingTextureAdmission},
    };
    size_t created = 0;
    for (const auto& hook : hooks) {
        if (MH_CreateHook(hook.target, hook.detour, hook.original) != MH_OK) {
            while (created) MH_RemoveHook(hooks[--created].target);
            return "BLP_HOOK_CREATE_FAILED";
        }
        ++created;
    }
    for (const auto& hook : hooks) {
        if (MH_QueueEnableHook(hook.target) != MH_OK) {
            while (created) MH_RemoveHook(hooks[--created].target);
            return "BLP_HOOK_QUEUE_FAILED";
        }
    }
    if (MH_ApplyQueued() != MH_OK) {
        while (created) MH_RemoveHook(hooks[--created].target);
        return "BLP_HOOK_ENABLE_FAILED";
    }
    InterlockedExchange(&textureHooksReady, 1);
    return nullptr;
}

const char* EnsureTextureCompatibility()
{
    const auto initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        return "BLP_HOOK_INIT_FAILED";
    static const char* failure = InstallTextureCompatibility();
    return failure;
}

