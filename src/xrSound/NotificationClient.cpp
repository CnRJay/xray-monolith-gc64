#include "stdafx.h"
#include "NotificationClient.h"

#include "SoundRender_Core.h"

CNotificationClient::CNotificationClient(CSoundRender_Core* owner)
    : m_cRef(1)
    , m_pEnumerator(nullptr)
    , m_pOwner(owner)
    , m_bComInitialized(false)
{
    InitializeSRWLock(&m_ownerLock);
    Start();
}

CNotificationClient::~CNotificationClient() 
{
    Close();
}

void CNotificationClient::Detach()
{
    AcquireSRWLockExclusive(&m_ownerLock);
    m_pOwner = nullptr;
    ReleaseSRWLockExclusive(&m_ownerLock);

    Close();
}

bool CNotificationClient::Start() 
{
    // Initialize the COM library for the current thread
    HRESULT ihr = CoInitialize(NULL);

    // RPC_E_CHANGED_MODE means COM already initialized in different mode - this is OK
    if (SUCCEEDED(ihr) || ihr == RPC_E_CHANGED_MODE) {
        m_bComInitialized = SUCCEEDED(ihr);

        // Create the device enumerator
        IMMDeviceEnumerator* pEnumerator = nullptr;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnumerator);
        if (SUCCEEDED(hr) && pEnumerator) {
            // Register for device change notifications
            hr = pEnumerator->RegisterEndpointNotificationCallback(this);
            if (SUCCEEDED(hr)) {
                m_pEnumerator = pEnumerator;
                return true;
            }
            pEnumerator->Release();
        }

        if (m_bComInitialized) {
            CoUninitialize();
            m_bComInitialized = false;
        }
    }

    return false;
}

void CNotificationClient::Close() 
{
    // Unregister the device enumerator
    if (m_pEnumerator) {
        m_pEnumerator->UnregisterEndpointNotificationCallback(this);
        m_pEnumerator->Release();
        m_pEnumerator = nullptr;
    }

    if (m_bComInitialized) {
        CoUninitialize();
        m_bComInitialized = false;
    }
}

STDMETHODIMP_(HRESULT __stdcall) CNotificationClient::OnDeviceAdded(LPCWSTR pwstrDeviceId) 
{
    // A new audio device has been added.
    return S_OK;
}


// IMMNotificationClient methods

STDMETHODIMP_(HRESULT __stdcall) CNotificationClient::OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDeviceId)
{
	// Only handle render (output) devices with console (default) role
    if (flow != eRender || role != eConsole)
        return S_OK;

    AcquireSRWLockShared(&m_ownerLock);
    if (m_pOwner)
        m_pOwner->bPendingDefaultDeviceSwitch.store(true, std::memory_order_release);
    ReleaseSRWLockShared(&m_ownerLock);
    return S_OK;
}

STDMETHODIMP_(HRESULT __stdcall) CNotificationClient::OnDeviceRemoved(LPCWSTR pwstrDeviceId)
{
    AcquireSRWLockShared(&m_ownerLock);
    if (m_pOwner)
        m_pOwner->bPendingDeviceListRefresh.store(true, std::memory_order_release);
    ReleaseSRWLockShared(&m_ownerLock);
    return S_OK;
}

STDMETHODIMP_(HRESULT __stdcall) CNotificationClient::OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState)
{
    AcquireSRWLockShared(&m_ownerLock);
    if (m_pOwner)
        m_pOwner->bPendingDeviceListRefresh.store(true, std::memory_order_release);
    ReleaseSRWLockShared(&m_ownerLock);
    return S_OK;
}

STDMETHODIMP_(HRESULT __stdcall) CNotificationClient::OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key)
{
    AcquireSRWLockShared(&m_ownerLock);
    if (m_pOwner)
        m_pOwner->bPendingDeviceListRefresh.store(true, std::memory_order_release);
    ReleaseSRWLockShared(&m_ownerLock);
    return S_OK;
}
