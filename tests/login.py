"""Exercise foreground-only operator input with generated markers, without TDLib."""
import os, sys, pty, select, signal, subprocess, tempfile, termios, time
from pathlib import Path

if not __debug__:
    raise RuntimeError("assertions required")

def check(path, inputs, expected, reader=False, client=None, pilot=None, reader_key=None, pair=None, prod=False):
    pid, fd = pty.fork()
    if not pid:
        if pilot:
            os.execv("build/native/td_pilot",["td_pilot","--prod-send-list" if prod else "--test-dc-send-list" if reader=="list" else "--test-dc-send",str(path),"--owner-key",pilot])
        if reader:
            os.execv("build/native/td_reader",["td_reader","--prod-list" if prod else {"check":"--test-dc-check","list":"--test-dc-list"}.get(reader,"--test-dc"),str(path)]+(["--client-uid",client] if client else [])+(["--client-uids",*pair] if pair else [])+(["--owner-key",reader_key] if reader_key else []))
        os.execv("build/native/td_login_test",["td_login_test",str(path)])
    output=b""
    hidden=[]
    secret=(b"hash",b"Hash",b"key",b"Key",b"Code",b"code",b"phone",b"Phone",b"password",b"SEND")
    end=time.monotonic()+8
    try:
        for item in inputs:
            prompt=b""
            while not prompt.endswith(b": "):
                assert select.select([fd],[],[],max(0,end-time.monotonic()))[0]
                prompt+=os.read(fd,4096)
            output+=prompt
            last=prompt.rsplit(b"\n",1)[-1]
            echo=bool(termios.tcgetattr(fd)[3]&termios.ECHO)
            # Secrets stay hidden; plain configuration answers are visible.
            assert echo!=any(word in last for word in secret),last
            if not echo:
                hidden.append(item)
            os.write(fd,item+b"\n")
        tail=b""
        resent=0
        while time.monotonic()<end:
            if select.select([fd],[],[],0.05)[0]:
                try:
                    chunk=os.read(fd,4096)
                except OSError:
                    chunk=b""
                output+=chunk
                tail+=chunk
                # A rejected answer is asked again; repeat it until startup aborts.
                if b"Not accepted" in tail and tail.endswith(b": ") and resent<3:
                    os.write(fd,item+b"\n")
                    resent+=1
                    tail=b""
            done,status=os.waitpid(pid,os.WNOHANG)
            if done:
                pid=0
                assert os.waitstatus_to_exitcode(status)==expected
                break
        assert not pid
        if pilot:
            prompt=(b"Type LIVE SEND to allow signed messages, attachments and reactions on Telegram's main network including owner-enabled automatic rules: " if prod else
                    b"Type TEST SEND to allow signed test-network messages, attachments and reactions including owner-enabled automatic rules: ")
            assert output.count(prompt)>=1
            output=output.replace(prompt,b"")
        # Confirmation words are named in the guidance; they are not secrets.
        assert all(value not in output for value in hidden if len(value)>2 and value not in (b"TEST SEND",b"LIVE SEND"))
    finally:
        if pid:
            os.kill(pid,signal.SIGKILL)
            os.waitpid(pid,0)
        os.close(fd)

with tempfile.TemporaryDirectory(dir="/tmp") as folder:
    root=Path(folder)
    path=root/"db"
    valid=[b"101",b"-202",b"9",b"1",b"500",b"a"*32,b"b"*64,b"928374"]
    # Never supply a valid credential set to a network-capable binary.
    if len(sys.argv)==2:
        public=subprocess.check_output([sys.argv[1],"enroll",str(root/"test.key")],text=True,timeout=5).strip()
        check(root/"refuse.sock",valid[:5]+[b"TEST READ"],1,pilot=public)
        assert not (root/"refuse.sock.td").exists()
        check(root/"allow.sock",valid[:5]+[b"TEST SEND",b"invalid_marker"],1,pilot=public)
        alternate=subprocess.check_output([sys.argv[1],"enroll",str(root/"alternate.key")],text=True,timeout=5).strip()
        original=(root/"allow.sock.td"/".tgairlock-test-v1").read_text()
        assert original.startswith("101/500/pilot-single/") and len(original.split("/")[-1])==64
        check(root/"allow.sock",valid[:5]+[b"TEST SEND"],1,pilot=alternate)
        check(root/"allow.sock",valid[:2]+[b"8"]+valid[3:5]+[b"TEST SEND"],1,pilot=public)
        check(root/"allow.sock",valid[:5],1,reader=True)
        check(root/"allow.sock",valid[:5]+[b"TEST SEND",b"invalid_marker"],1,pilot=public)
        assert (root/"allow.sock.td"/".tgairlock-test-v1").read_text()==original
        assert not (root/"allow.sock.td"/"pilot.sqlite").exists()
        # A mismatched roster must exit before reading any API secret.
        multi=root/"pilot-list.sock"
        first=[b"desk",b"-202",b"9",b"1"]
        second=[b"other",b"-202",b"10",b"1"]
        for entries,extra in ((first+second,[b"invalid_marker"]),(first+second,[b"invalid_marker"]),
                              (second+first,[]),(first+[b"other",b"-303",b"10",b"1"],[])):
            check(multi,[b"101",b"2"]+entries+[b"500",b"TEST SEND"]+extra,1,reader="list",pilot=public)
        check(multi,[b"101",b"2"]+first+second+[b"500",b"TEST SEND"],1,reader="list",pilot=alternate)
        signed=root/"signed-reader.sock"
        entries=[b"101",b"2"]+first+second+[b"500"]
        check(signed,entries+[b"invalid_marker"],1,reader="list",reader_key=public)
        check(signed,entries,1,reader="list",reader_key=alternate)
        check(signed,[b"101",b"2"]+second+first+[b"500"],1,reader="list",reader_key=public)
        check(signed,entries,1,reader="list")
        check(signed,entries+[b"invalid_marker"],1,reader="list",reader_key=public)
        marker=(root/"pilot-list.sock.td"/".tgairlock-test-v1").read_text()
        assert marker.startswith("101/500/pilot-list/") and len(marker.split("/")[-1])==64
        assert not (root/"pilot-list.sock.td"/"pilot.sqlite").exists()
        # Production uses a separate directory and marker; test confirmation is refused.
        check(multi,[b"101",b"2"]+first+second+[b"500",b"TEST SEND"],1,reader="list",pilot=public,prod=True)
        assert not (root/"pilot-list.sock.prod.td").exists()
        # A production folder binds the owner key and saves the chat list separately.
        check(multi,[b"101",b"2"]+first+second+[b"500",b"LIVE SEND",b"invalid_marker"],1,reader="list",pilot=public,prod=True)
        prod=root/"pilot-list.sock.prod.td"
        live=(prod/".tgairlock-test-v1").read_text()
        assert live.startswith("prod/101/500/pilot-owner/") and len(live.split("/")[-1])==64
        assert (root/"pilot-list.sock.td"/".tgairlock-test-v1").read_text()==marker
        saved=(prod/"roster").read_text()
        assert saved.startswith("tgairlock-roster-v1\naccount 101\napp 500\nnext 2\nadmin 0\n")
        assert "chat desk -202 9 1 0 1\n" in saved and "chat other -202 10 1 1 1\n" in saved
        assert oct((prod/"roster").stat().st_mode&0o777)=="0o600"
        # A restart reuses the saved list and asks only for confirmation and secrets.
        check(multi,[b"LIVE SEND",b"invalid_marker"],1,reader="list",pilot=public,prod=True)
        assert (prod/"roster").read_text()==saved and (prod/".tgairlock-test-v1").read_text()==live
        # A different owner key is refused even with a saved list.
        check(multi,[b"LIVE SEND"],1,reader="list",pilot=alternate,prod=True)
        assert (prod/".tgairlock-test-v1").read_text()==live
        # Older production folders bound the whole list; matching answers upgrade them once.
        old=root/"legacy.sock.prod.td"
        old.mkdir(mode=0o700)
        legacy=marker.replace("101/500/","prod/101/500/",1)
        (old/".tgairlock-test-v1").write_text(legacy)
        (old/".tgairlock-test-v1").chmod(0o600)
        check(root/"legacy.sock",[b"101",b"2"]+second+first+[b"500",b"LIVE SEND"],1,reader="list",pilot=public,prod=True)
        assert (old/".tgairlock-test-v1").read_text()==legacy and not (old/"roster").exists()
        check(root/"legacy.sock",[b"101",b"2"]+first+second+[b"500",b"LIVE SEND",b"invalid_marker"],1,reader="list",pilot=public,prod=True)
        assert (old/".tgairlock-test-v1").read_text()==live and (old/"roster").read_text()==saved
        check(root/"prod-reader.sock",entries+[b"invalid_marker"],1,reader="list",prod=True)
        assert (root/"prod-reader.sock.prod.td"/".tgairlock-test-v1").read_text().startswith("prod/101/500")
        assert not (root/"prod-reader.sock.td").exists()
        # An owner UID must differ from the worker and requires a separate client UID.
        for extra in (["--owner-uid",str(os.geteuid())],["--owner-uid","0"],["--owner-uid","x"]):
            r=subprocess.run(["build/native/td_pilot","--prod-send-list",str(root/"own.sock"),"--client-uid","4242"]+extra+["--owner-key",public],capture_output=True,input=b"",timeout=5)
            assert r.returncode==2 and not (root/"own.sock").exists()
    check(root/"invalid.sock",valid[:5]+[b"invalid_marker"],1,reader=True)
    check(root/"probe.sock",valid[:1]+[b"101"],1,reader="check")
    check(root/"self.sock",valid[:1]+[b"101"],1,reader=True)
    batch=[b"101",b"2",b"desk",b"-202",b"9",b"1"]
    for index,inputs in enumerate((
        [b"101",b"0"],[b"101",b"17"],batch+[b"bad/name"],batch+[b"x"*33],
        batch+[b"second",b"101"],batch+[b"second",b"777000"],
        batch+[b"second",b"303",b"1"],batch+[b"second",b"-202",b"9"],
        batch+[b"desk",b"-203",b"0"],batch+[b"second",b"-202",b"10",b"3651"],
    )):
        socket=root/f"deny{index}.sock"
        check(socket,inputs,1,reader="list")
        assert not Path(str(socket)+".td").exists()
    check(root/"batch.sock",batch+[b"second",b"-202",b"10",b"31",b"500",b"invalid_marker"],1,reader="list")
    assert (root/"batch.sock.td"/".tgairlock-test-v1").read_text()=="101/500"
    shared=root/"shared"
    shared.mkdir()
    os.chown(shared,-1,os.getegid())
    shared.chmod(0o710)
    peer=str(os.geteuid()+1)
    split=shared/"split.sock"
    pair=[peer,str(os.geteuid()+2)]
    def assigned(left,right):
        return batch+[left.encode(),b"second",b"-202",b"10",b"31",right.encode(),b"500"]
    check(split,batch+[str(os.geteuid()+3).encode()],1,reader="list",pair=pair)
    check(split,assigned(*pair)+[b"invalid_marker"],1,reader="list",pair=pair)
    check(split,assigned(*reversed(pair)),1,reader="list",pair=pair)
    check(split,assigned(*pair)+[b"invalid_marker"],1,reader="list",pair=pair)
    check(split,assigned(peer,str(os.geteuid()+3)),1,reader="list",pair=[peer,str(os.geteuid()+3)])
    assert (shared/("split.sock.td-"+peer)/".tgairlock-test-v1").read_text().startswith("101/500/client/"+peer+"/split/")
    endpoint=shared/"reader.sock"
    check(endpoint,valid[:5]+[b"invalid_marker"],1,reader="check",client=peer)
    state=shared/("reader.sock.td-"+peer)
    marker=state/".tgairlock-test-v1"
    assert state.stat().st_mode&0o777==0o700
    assert marker.stat().st_mode&0o777==0o600
    assert marker.read_text()=="101/500/client/"+peer
    assert not (shared/"reader.sock.td").exists()
    check(endpoint,valid[:5]+[b"invalid_marker"],1,reader=True,client=peer)
    marker.write_text("101/500/client/"+str(os.geteuid()+2))
    check(endpoint,valid[:5],1,reader=True,client=peer)
    check(path,valid[:3]+[b"-1"],1)
    check(path,valid[:3]+[b"3651"],1)
    check(path,valid,0)
    check(path,valid,0)
    check(path,[b"102"]+valid[1:5],1)
    unrelated=root/"unrelated"
    unrelated.mkdir(mode=0o700)
    check(unrelated,valid[:5],1)
    assert not list(unrelated.iterdir())
    assert path.stat().st_mode&0o777==0o700
    check(path,valid[:1]+[b"101"],1)
    check(path,valid[:1]+[b"777000"],1)
    check(path,valid[:5]+[b"a"*31],1)
    check(path,valid[:6]+[b"g"*64],1)
    check(path,valid[:7]+[b"x"*513],1)
    link=root/"link"
    link.symlink_to(path)
    check(link,valid[:5],1)
    for item in (path,path/".tgairlock-test-v1"):
        subprocess.run(["chmod","+a","everyone deny writeextattr",item],check=True)
        try:
            check(path,valid[:5],1)
        finally:
            subprocess.run(["chmod","-N",item],check=True)
    path.chmod(0o750)
    check(path,valid[:5],1)
    for mode in ("--test-dc","--test-dc-check","--test-dc-list","--prod-list","--prod","--prod-send-list"):
        reader=subprocess.run(["build/native/td_reader",mode,str(root/"sock")],
                          capture_output=True,input=b"",timeout=5)
        assert reader.returncode==2 and not (root/"sock").exists()
print("Offline terminal echo, input bounds, forbidden peers, directory protections and pipe refusal passed")
