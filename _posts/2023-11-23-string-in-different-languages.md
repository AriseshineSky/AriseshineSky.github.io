---
title: 不同程序语言的字符串实现
categories: [engineering, language-design]
description: 不同程序语言的字符串实现
keywords: 
mermaid: false
sequence: false
flow: false
mathjax: false
mindmap: false
mindmap2: false
---
# Frequently Asked Questions
**Q: Import fails on Windows: ``ImportError: DLL load failed: The specified module could not be found.``?**
1. Install [Visual C++ redistributable 2015](https://www.microsoft.com/en-us/download/details.aspx?id=48145)
2. Install [Universal C Runtime](https://support.microsoft.com/en-us/help/2999226/update-for-universal-c-runtime-in-windows)
3. Install "Media Foundation"  
    3.1 Install the Windows Server Essentials Experience role by using the following command on Windows PowerShell console: ```Add-WindowsFeature ServerEssentialsRole```  
    3.2 Install [Windows Server Essentials Media Pack](https://www.microsoft.com/en-us/download/details.aspx?id=40837)


