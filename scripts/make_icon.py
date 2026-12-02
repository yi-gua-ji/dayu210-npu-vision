import numpy as np
import cv2

img = np.zeros((216, 216, 3), dtype=np.uint8)
img[:] = (26, 13, 13)  # dark blue BGR
cv2.rectangle(img, (28, 118), (188, 168), (0, 119, 22), -1)     # green bar
cv2.rectangle(img, (48, 58), (96, 118), (55, 57, 255), -1)      # red box
cv2.rectangle(img, (120, 68), (168, 118), (31, 119, 230), -1)   # orange box
cv2.putText(img, 'NPU', (72, 205), cv2.FONT_HERSHEY_SIMPLEX, 0.9, (255, 255, 255), 2)
cv2.imwrite('/mnt/d/rbq/RunHe/app/RknnVision/AppScope/resources/base/media/app_icon.png', img)
cv2.imwrite('/mnt/d/rbq/RunHe/app/RknnVision/entry/src/main/resources/base/media/icon.png', img)
print('icons written')
