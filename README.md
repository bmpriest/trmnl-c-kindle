# TRMNL C(++) Kindle

After struggling to get official solutions for the TRMNL display to work on my jailbroken Kindle, specifically with BYOS options, I put this implementation together that uses C++. Very much a work in progress, but 

## Features
- Connects to BYOS, such as Inker!
  - Might/should connect to official TRMNL servers? Need to test
- View/edit settings in-app!
- Custom refresh rates, or use the server's

## Not yet implemented
- Screen rotation (app is currently in portrait, which wastes space)
- Config editing within app (it kinda works, but keyboard doesn't appear yet)
- Proper handling of sleep/screen time out

## Building for Kindle
1. Install [Kindle SDK prerequisites](https://kindlemodding.org/kindle-dev/gtk-tutorial/prerequisites.html)
2. Configure paths inside `build_kindlehf.sh` if needed
3. Run `./build_kindlehf.sh`
4. Output is the `TRMNL_C_KINDLE` directory (bin + KUAL config)
5. Copy to /extensions in your Kindle
6. Edit trmnl.conf with your api_key and base URL. (For certain BYOS solutions, you can use the Kindle's MAC Address as the api key)