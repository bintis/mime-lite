#include <mime/win32/mfapi.h>
#include <mime/win32/mfidl.h>

static unsigned failures;

static void check(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, lstrlenA(text), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    check(SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET)), "MFStartup succeeds");

    IMFSourceResolver *resolver = nullptr;
    check(SUCCEEDED(MFCreateSourceResolver(&resolver)) && resolver != nullptr, "MFCreateSourceResolver succeeds");
    if (resolver) {
        IMFSourceResolver *qi = nullptr;
        check(SUCCEEDED(resolver->lpVtbl->QueryInterface(resolver, &IID_IMFSourceResolver, (void **)&qi)) && qi == resolver,
              "IMFSourceResolver QueryInterface succeeds");
        if (qi)
            qi->lpVtbl->Release(qi);
        resolver->lpVtbl->Release(resolver);
    }

    IMFTopology *topo = nullptr;
    IMFTopologyNode *node = nullptr;
    check(SUCCEEDED(MFCreateTopology(&topo)) && topo != nullptr, "MFCreateTopology succeeds");
    check(SUCCEEDED(MFCreateTopologyNode(MF_TOPOLOGY_SOURCESTREAM_NODE, &node)) && node != nullptr,
          "MFCreateTopologyNode succeeds");
    if (topo && node) {
        MF_TOPOLOGY_TYPE type = MF_TOPOLOGY_MAX;
        check(SUCCEEDED(node->lpVtbl->GetNodeType(node, &type)) && type == MF_TOPOLOGY_SOURCESTREAM_NODE,
              "topology node keeps its type");
        check(SUCCEEDED(node->lpVtbl->SetTopoNodeID(node, 42)), "SetTopoNodeID succeeds");
        check(SUCCEEDED(topo->lpVtbl->AddNode(topo, node)), "IMFTopology::AddNode succeeds");
        WORD count = 0;
        check(SUCCEEDED(topo->lpVtbl->GetNodeCount(topo, &count)) && count == 1, "IMFTopology::GetNodeCount returns 1");
        IMFTopologyNode *by_id = nullptr;
        check(SUCCEEDED(topo->lpVtbl->GetNodeByID(topo, 42, &by_id)) && by_id == node,
              "IMFTopology::GetNodeByID finds added node");
        if (by_id)
            by_id->lpVtbl->Release(by_id);
        IMFCollection *sources = nullptr;
        DWORD src_count = 0;
        check(SUCCEEDED(topo->lpVtbl->GetSourceNodeCollection(topo, &sources)) && sources != nullptr,
              "GetSourceNodeCollection succeeds");
        if (sources) {
            check(SUCCEEDED(sources->lpVtbl->GetElementCount(sources, &src_count)) && src_count == 1,
                  "source node collection contains added source node");
            sources->lpVtbl->Release(sources);
        }
        check(SUCCEEDED(topo->lpVtbl->Clear(topo)), "IMFTopology::Clear succeeds");
    }
    if (node)
        node->lpVtbl->Release(node);

    IMFMediaSession *session = nullptr;
    check(SUCCEEDED(MFCreateMediaSession(nullptr, &session)) && session != nullptr, "MFCreateMediaSession succeeds");
    if (session) {
        DWORD caps = 99;
        check(SUCCEEDED(session->lpVtbl->SetTopology(session, 0, topo)), "IMFMediaSession::SetTopology succeeds");
        check(SUCCEEDED(session->lpVtbl->GetSessionCapabilities(session, &caps)) && caps == 0,
              "GetSessionCapabilities succeeds");
        check(SUCCEEDED(session->lpVtbl->Shutdown(session)), "IMFMediaSession::Shutdown succeeds");
        session->lpVtbl->Release(session);
    }
    if (topo)
        topo->lpVtbl->Release(topo);

    IMFActivate *audio = nullptr, *video = nullptr;
    check(SUCCEEDED(MFCreateAudioRendererActivate(&audio)) && audio != nullptr,
          "MFCreateAudioRendererActivate succeeds");
    check(SUCCEEDED(MFCreateVideoRendererActivate(nullptr, &video)) && video != nullptr,
          "MFCreateVideoRendererActivate succeeds");
    if (audio) {
        check(SUCCEEDED(audio->lpVtbl->SetUINT32(audio, &MF_MT_AUDIO_NUM_CHANNELS, 2)),
              "audio renderer activate stores attributes");
        UINT32 ch = 0;
        check(SUCCEEDED(audio->lpVtbl->GetUINT32(audio, &MF_MT_AUDIO_NUM_CHANNELS, &ch)) && ch == 2,
              "audio renderer activate reads attributes");
        audio->lpVtbl->Release(audio);
    }
    if (video)
        video->lpVtbl->Release(video);

    check(SUCCEEDED(MFShutdown()), "MFShutdown succeeds");
    if (!failures)
        check(TRUE, "REGRESSION PASS mf-session-topology");
    ExitProcess(failures ? 1 : 0);
}
