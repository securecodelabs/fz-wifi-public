from pathlib import Path
import json, struct, subprocess, tempfile
root=Path(__file__).resolve().parents[1]
projects=root.parent
stage=root/'.tools/pcapng-integration'
stage.mkdir(parents=True, exist_ok=True)
out=Path(tempfile.mkdtemp(prefix='roundtrip-',dir=stage))
writer=projects/'putty-log2pcap-public/target/release/putty-log2pcap.exe'
converter=projects/'wifi-cap2hashcat-public/target/release/wifi-cap2hashcat.exe'
header=struct.pack('<IHHIIII',0xa1b2c3d4,2,4,0,0,2319,127)
radio=bytes.fromhex('00000f002a000000006c09800000d6')
assert len(radio)==15
cases=[]
for line in (projects/'wifi-cap2hashcat-public/tests/fixtures/security-profiles.txt').read_text().splitlines():
    if line.startswith('CASE '): name=line.split()[1];frames=[]
    elif line.startswith('FRAME '):
        _,time,attempt,data=line.split();packet=radio+bytes.fromhex(data)
        frames.append((int(time),packet))
    elif line=='END':cases.append((name,frames))
def packets(data,ng):
    found=[];pos=0 if ng else 24
    while pos<len(data):
        if ng:
            kind,size=struct.unpack_from('<II',data,pos)
            assert size%4==0 and struct.unpack_from('<I',data,pos+size-4)[0]==size
            if kind==6:
                iface,hi,lo,cap,orig=struct.unpack_from('<IIIII',data,pos+8)
                found.append(((hi<<32)|lo,cap,orig,data[pos+28:pos+28+cap]))
            pos+=size
        else:
            sec,us,cap,orig=struct.unpack_from('<IIII',data,pos)
            found.append((sec*1000000+us,cap,orig,data[pos+16:pos+16+cap]));pos+=16+cap
    return found
for name,frames in cases:
    raw=bytearray(header)
    for time,packet in frames:raw+=struct.pack('<IIII',1700000000,time,len(packet),len(packet))+packet
    source=out/(name+'.pcap');dest=out/(name+'.pcapng');source.write_bytes(raw)
    p=subprocess.run([writer,source,'--input-pcap','--output',dest,'--json'],capture_output=True,text=True)
    assert p.returncode==0,(name,p.stderr)
    assert packets(raw,False)==packets(dest.read_bytes(),True),name
    a=subprocess.run([converter,source],capture_output=True,text=True)
    b=subprocess.run([converter,dest],capture_output=True,text=True)
    assert a.returncode in (0,2) and b.returncode==a.returncode,(name,a.stderr,b.stderr)
    assert a.stdout==b.stdout,name
sd=projects/'fz-wifi-companion-public/.tools/tests/sd-fixture.pcapng'
report=out/'sd-report.json'
p=subprocess.run([converter,sd,'--report',report],capture_output=True,text=True)
assert p.returncode==2,p.stderr
metadata=json.loads(report.read_text())['embedded_metadata'][0]['data']
assert metadata['source_records']==1 and metadata['source_bytes']==97
assert metadata['capture']['schema_version']==3
(stage/'roundtrip-results.json').write_text(json.dumps({'cases':len(cases),'packets_and_timestamps_equal':True,'hashcat_records_equal':True,'c_sd_metadata_parsed':True,'artifacts':str(out)},indent=2))
print(f'PASS: {len(cases)} C/Rust cipher fixtures preserve packet bytes, timestamps and HC22000 results; C SD PCAPNG metadata parsed')
