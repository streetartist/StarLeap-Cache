#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <msiquery.h>

/* Use the same machine-wide names as the desktop and the disk provider.
 * Installing, repairing or uninstalling must never end an active disk session. */
__declspec(dllexport) UINT WINAPI CheckIdle(MSIHANDLE install)
{
    const wchar_t *names[] = { L"Global\\StarLeap.CacheConsole.v1", L"Global\\StarLeap.Cache.Engine.v1" };
    for (unsigned int i = 0; i < sizeof names / sizeof names[0]; ++i) {
        HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, names[i]);
        if (!mutex && GetLastError() == ERROR_FILE_NOT_FOUND) continue;
        if (mutex) CloseHandle(mutex);
        MSIHANDLE record = MsiCreateRecord(1);
        if (record) {
            MsiRecordSetInteger(record, 1, 25001);
            MsiProcessMessage(install, INSTALLMESSAGE_ERROR, record);
            MsiCloseHandle(record);
        }
        return ERROR_INSTALL_FAILURE;
    }
    return ERROR_SUCCESS;
}
